#include <QGuiApplication>
#include <QObject>
#include <QWidget>
#include <qmetaobject.h>

#include "input_context.h"

#include "utils-hildon.h"
#include "utils-xcb.h"

#define DEFAULT_LONG_PRESS_TIMEOUT 600

#define GDK_ISO_ENTER  0xfe34
#define COMPOSE_KEY    Qt::Key_Multi_key   // "Ch" key
#define LEVEL_KEY      Qt::Key_AltGr       //"Fn" key

static bool isAltRKey(const QKeyEvent *event) {
  return event->key() == Qt::Key_Alt &&
         event->nativeVirtualKey() == XK_Alt_R;
}

//Keyboard layout levels
#define BASE_LEVEL 0
#define NUMERIC_LEVEL 2
#define LOCKABLE_LEVEL 4

static void deadKeyToUnicodeCombiningChar(int qtkeycode, QChar &combiningChar, QChar &plainChar);

QHildonInputContext::QHildonInputContext() :
      m_inputMode(HILDON_GTK_INPUT_MODE_FULL),
      m_lastKeyWidget(nullptr),
      m_lastInternalChange(false),
      m_mask(0),
      m_options(0),
      m_textCursorPosOnPress(0),
      m_autoUpper(false),
      lastInternalChange(false),
      m_spaceAfterCommit(false),
      m_lastQtKeyCode(Qt::Key_unknown),
      m_triggerMode(HILDON_IM_TRIGGER_NONE),
      m_commitMode(HILDON_IM_COMMIT_REDIRECT),
      m_lastCommitMode(HILDON_IM_COMMIT_REDIRECT) {
  qDebug() << "QHildonInputContext created";

  // xcb connection for this application
  QXcb::CONNECTION = QX11Info::connection();
  if (!QXcb::CONNECTION)
    qWarning() << "Failed to retrieve xcb_connection_t*";

  // install native event filter
  m_eventFilter = new QHildonEventFilter(this);
  if (const auto currentApp = qGuiApp) {
    currentApp->installNativeEventFilter(m_eventFilter);
    is_gui = true;
  } else {
    qWarning() << "No application!";
  }

  // generate lookups
  QXcb::initialiseHildonAtoms();
  QXcb::initialiseHildonComEnums();

  // long press timer
  m_long_press_hold_cancel_timer = new QTimer(this);
  m_long_press_hold_cancel_timer->setSingleShot(true);
  // this timeout is the amount of time to wait until we know
  // that we're not repeating keys anymore. We cannot rely on
  // isAutoRepeat.
  m_long_press_hold_cancel_timer->setInterval(300);
  connect(m_long_press_hold_cancel_timer, &QTimer::timeout, this, &QHildonInputContext::onLongPressResetState);

  QXcb::clearMappings();
}

void QHildonInputContext::update(Qt::InputMethodQueries) {
  // qDebug() << "HIM: update(): lastInternalChange =" << lastInternalChange;
  updateInputMethodHints();
  sendInputMode();

  if (lastInternalChange) {
    //Autocase update
    checkSentenceStart();
    lastInternalChange = false;
  }
}

bool QHildonInputContext::filterEvent(const QEvent *event) {
  QWidget *focusWidget = QApplication::focusWidget();
  if (!focusWidget)
    return false;

  switch (event->type()){
    case QEvent::KeyPress:
    case QEvent::KeyRelease: {
      m_triggerMode = HILDON_IM_TRIGGER_KEYBOARD;
      return filterKey(focusWidget, dynamic_cast<const QKeyEvent *>(event), false);
    }
    default:
      break;
  }

  return false;
}

void QHildonInputContext::onLongPressResetState() { m_long_press_committed = false; }

/*! \internal
 * Filters spontaneous keyevents then elaborates them and updates the Hildon Main UI
 * via xcb. In some cases it creates and posts a new keyevent
 * as no spontaneous event.
 *
 * Converted from Qt4 -> Qt6: https://github.com/community-ssu/qt-x11-maemo/blob/b3282763fc0a95b7f6eddc7b8caf7406003975ac/src/gui/inputmethod/qhildoninputcontext_x11.cpp#L679
 */
bool QHildonInputContext::filterKey(QWidget *keywidget, const QKeyEvent *event, bool isLongPress) {
  // Ignore events without extended information.
  if (event->nativeScanCode() == 0 && event->nativeVirtualKey() == 0)
    return false;

  const quint32 state = event->nativeModifiers();
  const quint32 keycode = event->nativeScanCode();
  auto keysym = static_cast<KeySym>(event->nativeVirtualKey());
  const int qtkeycode = event->key();

  QWidget *focusWidget = QApplication::focusWidget();
  Qt::InputMethodHints hints = Qt::ImhNone;
  if (focusWidget)
    hints = focusWidget->inputMethodHints();

  Qt::KeyboardModifiers modifiers = event->modifiers();
  bool isAutoRepeat = event->isAutoRepeat();
  bool isControlKey = qtkeycode == Qt::Key_Return || qtkeycode == Qt::Key_Enter || keysym == GDK_ISO_ENTER || qtkeycode == Qt::Key_Backspace;
  QString commitString;

  if (event->type() == QEvent::KeyPress)
    m_lastCommitString.clear();

  if (lastRepeatedKeycode && lastRepeatedKeycode == keycode)
    isAutoRepeat = true;

  // long press functionality
  // note: differs from the Qt4 code @ qt-x11-maemo
  // 1) if this branch hits, we're at the end of a long-press at which point we need to replace a character
  // 2) We detect this early, condition: m_long_press_enabled && isAutoRepeat
  // 3) We immediately replace the character with its level 3 equivalent
  // 4) Via `m_long_press_hold_cancel_timer` we wait till the user has quit long-pressing
  //    at which point we reset the state
  if (m_long_press_enabled && !isControlKey && isAutoRepeat && !m_long_press_committed) {
    const int oldMask = m_mask;

    cancelPreedit();

    if (m_mask & HILDON_IM_LEVEL_LOCK_MASK)
      m_mask &= ~(HILDON_IM_LEVEL_LOCK_MASK | HILDON_IM_LEVEL_STICKY_MASK);
    else
      m_mask |= HILDON_IM_LEVEL_STICKY_MASK;

    xkb_keysym_t keysymOut;

    // note: perhaps similar to: QXcb::getKeySymForLevel(keycode, LOCKABLE_LEVEL);
    commitString = QXcb::translateKeycodeAndState(static_cast<xcb_keycode_t>(keycode), STATE_LEVEL_MASK, keysymOut);

    // empty = no associated level3 key, use base level
    // this replicates behavior in gtk input fields; long-pressing keys
    // with an unknown level3 associated will result in a single
    // character (and not repeat).
    if (commitString.isEmpty()) {
      KeySym ks = QXcb::getKeySymForLevel(keycode, BASE_LEVEL);
      commitString = QXcb::maemo5TranslateKeySym(ks);
    }

    // keydown
    auto *press = new QKeyEvent(
      QEvent::KeyPress,
      qtkeycode,
      modifiers,
      keycode,
      keysym,
      state,
      commitString,
      false,
      static_cast<ushort>(commitString.size())
    );

    QCoreApplication::sendEvent(keywidget, press);

    // keyup
    auto *release = new QKeyEvent(
      QEvent::KeyRelease,
      qtkeycode,
      modifiers,
      keycode,
      keysym,
      state,
      QString(),
      false,
      0
    );

    QCoreApplication::sendEvent(keywidget, release);

    sendKey(keywidget, Qt::Key_Left);
    sendKey(keywidget, Qt::Key_Backspace);
    sendKey(keywidget, Qt::Key_Right);

    m_mask = oldMask;
    m_long_press_committed = true;
    m_long_press_current_keycode = keycode;
    ++m_long_press_release_counter;
    return true;
  }

  if (m_long_press_committed) {
    if (event->type() == QEvent::KeyRelease)
      --m_long_press_release_counter;

    if (m_long_press_current_keycode == keycode &&
        m_long_press_release_counter > 0) {
      // as long as m_long_press_committed is active, we will
      // not consume the same repeating keys. This prevents
      // multiple long-press actions whilst in long-press.
      m_long_press_hold_cancel_timer->start();
      return true;
    }

    // reset
    m_long_press_committed = false;
  }

  qDebug() << "HIM: filterKey"
    << (event->type() == QEvent::KeyPress ? "press" : "release")
    << "Auto:" << isAutoRepeat
    << "Mask:" << QString::number(m_mask, 16)
    << "state:" << state
    << "options:" << m_options
    << "keycode:" << keycode
    << "keysym:" << QString::number((quint32)keysym, 16)
    << "QtKey:" << qtkeycode
    << "Text:" << event->text()
    << "(" << event->text().length() << ")";

  // reset static vars when the widget changes
  if (keywidget != m_lastKeyWidget){
    m_mask = 0;
    m_lastKeyWidget = keywidget;
    m_lastQtKeyCode = 0;
    m_combiningChar = m_plainCombiningChar = QChar();
  }

  // drop auto-repeated keys for COMPOSE_KEY
  if (qtkeycode == COMPOSE_KEY && isAutoRepeat)
    return true;
  if (!qtkeycode)
    return true;

  //1. a dead key will not be immediately commited, but combined with the next key
  if ((qtkeycode >= Qt::Key_Dead_Grave && qtkeycode <= Qt::Key_Dead_Horn) && (event->type() == QEvent::KeyPress))
    m_mask |= HILDON_IM_DEAD_KEY_MASK;
  else
    m_mask &= ~HILDON_IM_DEAD_KEY_MASK;

  if (m_mask & HILDON_IM_DEAD_KEY_MASK && m_combiningChar.isNull()) {
    deadKeyToUnicodeCombiningChar(qtkeycode, m_combiningChar, m_plainCombiningChar);
    return true;
  }

  /*2. pressing any key while the compose key is pressed will keep that
   *   character from being directly submitted to the application. This
   *   allows the IM process to override the interpretation of the key
   */
  if (qtkeycode == COMPOSE_KEY)
  {
    if (event->type() == QEvent::KeyPress)
      m_mask |= HILDON_IM_COMPOSE_MASK;
    else
      m_mask &= ~HILDON_IM_COMPOSE_MASK;
  }

  // 3 Sticky and locking keys initialization
  if (event->type() == QEvent::KeyRelease) {
    if (qtkeycode == LEVEL_KEY || isAltRKey(event)){
      qDebug() << "HIM: updating level sticky/lock state";

      bool wasPressAndRelease = (m_lastQtKeyCode == LEVEL_KEY || m_lastQtKeyCode == Qt::Key_Alt ||
                                      m_lastQtKeyCode == Qt::Key_AltGr) ||
                                    (event->nativeVirtualKey() == XK_Alt_R && m_lastQtKeyCode == 0) ||
                                    (qtkeycode == LEVEL_KEY && m_lastQtKeyCode == 0);
      setMaskState(&m_mask,
                HILDON_IM_LEVEL_LOCK_MASK,
                HILDON_IM_LEVEL_STICKY_MASK,
                wasPressAndRelease);
    }
    else if (qtkeycode == Qt::Key_Shift ){
      qDebug() << "HIM: updating shift sticky/lock state";

      setMaskState(&m_mask,
        HILDON_IM_SHIFT_LOCK_MASK,
        HILDON_IM_SHIFT_STICKY_MASK,
        m_lastQtKeyCode == Qt::Key_Shift);
    }
  }

  if (qtkeycode == Qt::Key_Tab){
    commitString = QLatin1String("\t");
  }

  // invert the level key when in tele or special mode
  bool invertLevelKey = false;
  if ((m_inputMode & HILDON_GTK_INPUT_MODE_FULL) != HILDON_GTK_INPUT_MODE_FULL)
    invertLevelKey = (m_inputMode & HILDON_GTK_INPUT_MODE_ALPHA) == 0  &&
                     (m_inputMode & HILDON_GTK_INPUT_MODE_HEXA)  == 0  &&
                     ((m_inputMode & HILDON_GTK_INPUT_MODE_TELE) ||
                     (m_inputMode & HILDON_GTK_INPUT_MODE_SPECIAL));
  bool isShifted = (m_mask & (HILDON_IM_SHIFT_STICKY_MASK | HILDON_IM_SHIFT_LOCK_MASK)) || (state & STATE_SHIFT_MASK);
  bool isLeveled = (m_mask & (HILDON_IM_LEVEL_STICKY_MASK | HILDON_IM_LEVEL_LOCK_MASK)) || (state & STATE_LEVEL_MASK);

  /* 5. When the level key is in sticky or locked state, translate the
   *    keyboard state as if that level key was being held down.
   */
  /* If the input mode is strictly numeric and the digits are level
   *  shifted on the layout, it's not necessary for the level key to
   *  be pressed at all.
   */
  if (invertLevelKey || ((m_options & HILDON_IM_AUTOLEVEL_NUMERIC) &&
    ((m_inputMode & HILDON_GTK_INPUT_MODE_FULL) == HILDON_GTK_INPUT_MODE_NUMERIC))) {

    /* the level key is inverted
    when level or shift key is pressed use normal level
    otherwise use numeric level*/
    if (!isLeveled) {
      KeySym ks = QXcb::getKeySymForLevel(keycode, NUMERIC_LEVEL);
      QString string = QXcb::maemo5TranslateKeySym(ks);
      if (!string.isEmpty()) {
        keysym = ks;
        commitString = string;
      }
    } else {
      KeySym ks = QXcb::getKeySymForLevel(keycode, BASE_LEVEL);
      QString string = QXcb::maemo5TranslateKeySym(ks);
      if (!string.isEmpty()) {
        keysym = ks;
        commitString = string;
      }
    }
  }
  /* The input is forced to a predetermined level
   */
  else if (isLeveled) {
    xkb_keysym_t keysymOut;
    commitString = QXcb::translateKeycodeAndState(static_cast<xcb_keycode_t>(keycode), STATE_LEVEL_MASK, keysymOut);
    keysym = keysymOut;
  }
  else if (m_options & HILDON_IM_LOCK_LEVEL) {
    KeySym ks = QXcb::getKeySymForLevel(keycode, LOCKABLE_LEVEL);
    QString string = QXcb::maemo5TranslateKeySym(ks);

    qDebug() << "HIM: LOCK_LEVEL: mapped to KeySym:" << QString::number(int(ks), 16)
       << "Text length:" << string.length()
       << "Text:" << string
       << "First char unicode:"
       << (string.isEmpty() ? 0xffff : string[0].unicode());

    if (ks && !string.isEmpty() && string.at(0).unicode()) {
      KeySym lower = NoSymbol;
      KeySym upper = NoSymbol;

      QXcb::xcbConvertCase(ks, lower, upper);

      qDebug() << "HIM: LOCK_LEVEL case conversion"
        << "lower:" << QString::number((quint32)lower, 16)
        << "upper:" << QString::number((quint32)upper, 16)
        << "isShifted:" << isShifted;

      if (string.at(0).isPrint()) {
        if (isShifted) {
          commitString = string.toUpper();
          keysym = upper;
        } else {
          commitString = string.toLower();
          keysym = lower;
        }

        qDebug() << "HIM: LOCK_LEVEL final"
          << "commitString:" << commitString
          << "keysym:" << QString::number((quint32)keysym, 16);
      }
    }
  }
  // 6. Shift lock or holding the shift down forces uppercase, ignoring autocap
  else if (isShifted) {
    xkb_keysym_t keysymOut;

    qDebug() << "HIM: shifted translation start"
      << "existing commitString:" << commitString;

    commitString = QXcb::translateKeycodeAndState(static_cast<xcb_keycode_t>(keycode), STATE_SHIFT_MASK, keysymOut);

    qDebug() << "HIM: shifted translation result"
      << "commitString:" << commitString
      << "keysymOut:" << QString::number((quint32)keysymOut, 16);

    keysym = keysymOut;
  }

  /* Hardware keyboard autocapitalization  */
  if (m_autoUpper && (m_inputMode & HILDON_GTK_INPUT_MODE_AUTOCAP)) {
    qDebug() << "HIM: Auto-cap";
    QChar currentChar;
    KeySym lower = NoSymbol;
    KeySym upper = NoSymbol;

    if (commitString.isEmpty()) {
      QString ks = QXcb::maemo5TranslateKeySym(keysym);
      if (!ks.isEmpty())
        currentChar = ks.at(0);
    } else {
      currentChar = commitString.at(0);
    }

    QXcb::xcbConvertCase(keysym, lower, upper);

    if (currentChar.isPrint()) {
      if (state & STATE_SHIFT_MASK) {
        currentChar = currentChar.toLower();
        keysym = lower;
      } else {
        currentChar = currentChar.toUpper();
        keysym = upper;
      }
      commitString = QString(currentChar); //sent to the widget
    }
  }
  //F. word completion manipulation (for fremantle)
  if (event->type() == QEvent::KeyPress &&
    m_lastCommitMode == HILDON_IM_COMMIT_PREEDIT &&
    !m_preEditBuffer.isNull())
  {
    switch (qtkeycode){
      case Qt::Key_Right:{
        commitPreEditBuffer();
        return true;
      }
      case Qt::Key_Backspace:
      case Qt::Key_Up:
      case Qt::Key_Down:
      case Qt::Key_Left:{
        cancelPreedit();
        return true;
     }

     case Qt::Key_Return:
     case Qt::Key_Enter: {
        cancelPreedit();
        break;
     }
     default: {
       if (keysym == GDK_ISO_ENTER)
          cancelPreedit();
       break;
     }
    }
  }

  //7. Sticky and lock state reset
  if (event->type() == QEvent::KeyRelease) {
    if (qtkeycode != Qt::Key_Shift ) {
      /* If not locked, pressing any character resets shift state */
      if ((m_mask & HILDON_IM_SHIFT_LOCK_MASK) == 0) {
        qDebug() << "HIM: clearing shift sticky mask";
        m_mask &= ~HILDON_IM_SHIFT_STICKY_MASK;
      }
    }

    if (qtkeycode != LEVEL_KEY && !isAltRKey(event)) {
      /* If not locked, pressing any character resets level state */
      if ((m_mask & HILDON_IM_LEVEL_LOCK_MASK) == 0) {
        qDebug() << "HIM: clearing level sticky mask";
        m_mask &= ~HILDON_IM_LEVEL_STICKY_MASK;
      }
    }
  }

  m_lastQtKeyCode = qtkeycode;

  if (event->type() == QEvent::KeyRelease || state & STATE_CONTROL_MASK) {
    qDebug() << "HIM: passthrough key event"
      << "type:" << event->type()
      << "ctrl:" << bool(state & STATE_CONTROL_MASK);

    //Prevent Symbol Picker for following hints
    if ((hints & (Qt::ImhFormattedNumbersOnly | Qt::ImhDigitsOnly | Qt::ImhDialableCharactersOnly))) {
      qDebug() << "HIM: passthrough blocked by input hints";
      return false;
    }

    sendKeyEvent(keywidget, event->type(), state, keysym, keycode);
    return false;
  }


  /* 8. Pressing a dead key twice, or if followed by a space, inputs
   *    the dead key's character representation
   */
  if ((m_mask & HILDON_IM_DEAD_KEY_MASK || qtkeycode == Qt::Key_Space) && !m_combiningChar.isNull()) {
    QChar thisChar, dummy;
    deadKeyToUnicodeCombiningChar(qtkeycode, thisChar, dummy);
    if ((thisChar == m_combiningChar) || qtkeycode == Qt::Key_Space)
      commitString = QString(m_plainCombiningChar);
    else
      commitString = QString::fromUtf8(QXcb::XKeysymToStringQt(keysym));
    m_combiningChar = m_plainCombiningChar = QChar();
  } else {
    /* Regular keypress */
    if (m_mask & HILDON_IM_COMPOSE_MASK) {
      sendKeyEvent(keywidget, event->type(),state, keysym, keycode);
      return true;
    } else if (commitString.isEmpty() && qtkeycode != Qt::Key_Backspace) {
      commitString = event->text();
    }
  }

  /* Control keys should not produce commitString, if they do it's a bug
     on keymap side and we have to workaround this here */
  if (qtkeycode == Qt::Key_Return || qtkeycode == Qt::Key_Enter ||
    keysym == GDK_ISO_ENTER || qtkeycode == Qt::Key_Backspace) {
    commitString = QString();
    lastInternalChange = true;
  } else if (qtkeycode == Qt::Key_Shift || qtkeycode == Qt::Key_AltGr ||
             qtkeycode == Qt::Key_Alt || qtkeycode == Qt::Key_Control) {
    commitString = QString();
  }

  // Shift-Backspace is translated to Shift-Delete, which does not work...
  if (qtkeycode == Qt::Key_Delete && (modifiers & Qt::ShiftModifier)) {
    modifiers &= ~Qt::ShiftModifier;
    commitString.clear();
  }

  // sanity check
  if (commitString.length() == 1 && commitString.at(0) == QChar(0))
    commitString.clear();

  // check for input mode restrictions
  if (!commitString.isEmpty() && (hints & Qt::ImhExclusiveInputMask)) {
    for (int i = 0; i < commitString.length(); ++i) {
      QChar c = commitString.at(i);
      bool ok = false;

      if (hints & Qt::ImhDigitsOnly)
        ok |= c.isDigit() || c == QLatin1Char('-');
      if (hints & Qt::ImhFormattedNumbersOnly)
        ok |= c.isDigit() || QString::fromLatin1("-.,").contains(c, Qt::CaseSensitive);
      if (hints & Qt::ImhUppercaseOnly)
        ok |= c.isLetter() && c.isUpper();
      if (hints & Qt::ImhLowercaseOnly)
        ok |= c.isLetter() && c.isLower();
      if (hints & Qt::ImhDialableCharactersOnly)
        ok |= c.isDigit() || QString::fromLatin1("#*+pP").contains(c, Qt::CaseSensitive);
      if (hints & Qt::ImhEmailCharactersOnly)
        ok = c.isPrint();
      if (hints & Qt::ImhUrlCharactersOnly)
        ok = c.isPrint();

      if (!ok) {
        cancelPreedit();
        return true;
      }
    }
  }

  if (!commitString.isEmpty()) {
    //entering a new character cleans the preedit buffer
    cancelPreedit();

    /* Pressing a dead key followed by a regular key combines to form
     * an accented character
     */
    if (!m_combiningChar.isNull()) {
        commitString.append(m_combiningChar);//This will be sent to the widget
        commitString = commitString.normalized(QString::NormalizationForm_C);
        keysym = QXcb::XStringToKeysymQt(qPrintable(commitString)); //This will be sent to the IM
    }

    if (!commitString.isEmpty() && isAutoRepeat)
        return true;

    // Create the new event with the elaborate information,
    // then it adds the event to the events queue

    qDebug() << "HIM: Committing:" << commitString
         << "(" + QString::number(commitString.length()) + ")"
         << "... first:" << (commitString.isEmpty() ? 0 : commitString.at(0).unicode());

    m_lastCommitString = commitString;

    auto *ke = new QKeyEvent(
      event->type(),
      qtkeycode,
      modifiers,
      keycode,
      keysym,
      state,
      commitString,
      false,
      static_cast<ushort>(commitString.size())
    );

    if (isLongPress) {
      qDebug() << "HIM: Long press sending" << ke;
      QCoreApplication::sendEvent(keywidget, ke);
      delete ke;
    } else {
      QCoreApplication::postEvent(keywidget, ke);
    }

    //Send the new keysym
    sendKeyEvent(keywidget, event->type(), state, keysym, keycode);

    /* Non-printable characters invalidate any previous dead keys */
    if (qtkeycode != Qt::Key_Shift)
        m_combiningChar = m_plainCombiningChar = QChar();

    lastInternalChange = true;
    return true;
  } else {
    //Send the new keysym
    sendKeyEvent(keywidget, event->type(), state, keysym, keycode);
    return false;
  }
}

bool QHildonInputContext::parseHildonCommand(xcb_client_message_event_t *event) {
  const QHildonIMAtom msg_atom = HILDON_ATOM_MAP[event->type];
  const auto message_format = event->format;

  // qDebug() << "HIM: parse" << HILDON_ATOM_MAP[event->type].name;

  if (msg_atom.hildon_enum == HILDON_IM_INSERT_UTF8 && message_format == HILDON_IM_INSERT_UTF8_FORMAT) {
    // qDebug() << "HIM: parse( HILDON_IM_INSERT_UTF8_FORMAT )";

    const auto *msg = reinterpret_cast<HildonIMInsertUtf8Message *>(&event->data);
    insertUtf8(msg->msg_flag, QString::fromUtf8(msg->utf8_str));
    return true;
  } else if (msg_atom.hildon_enum == HILDON_IM_COM) {
    auto *msg = reinterpret_cast<HildonIMComMessage *>(&event->data);
    if (!HILDON_COM_MAP.contains(msg->type)) {
      qWarning() << QString("HIM: parse( _HILDON_IM_COM / unknown type %1, skipping)").arg(msg->type);
      return false;
    }

    auto com = HILDON_COM_MAP[msg->type];
    m_options = msg->options;

    qDebug() << "HIM: parse( _HILDON_IM_COM /" << com.name << ")";

    switch (msg->type) {
      // Handle Keys msgs
      case HILDON_IM_CONTEXT_HANDLE_ENTER:
        sendKey(m_currentFocus, Qt::Key_Enter);
        return true;
      case HILDON_IM_CONTEXT_HANDLE_TAB:
        sendKey(m_currentFocus, Qt::Key_Tab);
        return true;
      case HILDON_IM_CONTEXT_HANDLE_BACKSPACE:
        sendKey(m_currentFocus, Qt::Key_Backspace);
        return true;
      case HILDON_IM_CONTEXT_HANDLE_SPACE:
        insertUtf8(HILDON_IM_MSG_CONTINUE, QChar(Qt::Key_Space));
        commitPreEditBuffer();
        return true;

      // Handle Clipboard msgs
      case HILDON_IM_CONTEXT_CLIPBOARD_SELECTION_QUERY:
        answerClipboardSelectionQuery(m_currentFocus);
        return true;
      case HILDON_IM_CONTEXT_CLIPBOARD_PASTE:
        if (const QClipboard *clipboard = QApplication::clipboard()) {
          QInputMethodEvent e;
          e.setCommitString(clipboard->text());
          QApplication::sendEvent(m_currentFocus, &e);
        }
        return true;
      case HILDON_IM_CONTEXT_CLIPBOARD_COPY:
        if (QClipboard *clipboard = QApplication::clipboard())
          clipboard->setText(m_currentFocus->inputMethodQuery(Qt::ImCurrentSelection).toString());
        return true;
      case HILDON_IM_CONTEXT_CLIPBOARD_CUT:
        if (QClipboard *clipboard = QApplication::clipboard()) {
          clipboard->setText(m_currentFocus->inputMethodQuery(Qt::ImCurrentSelection).toString());
          QInputMethodEvent ev;
          QApplication::sendEvent(m_currentFocus, &ev);
        }
        return true;

      // Handle commit mode msgs
      case HILDON_IM_CONTEXT_DIRECT_MODE:
        setCommitMode(HILDON_IM_COMMIT_DIRECT);
        return true;
      case HILDON_IM_CONTEXT_BUFFERED_MODE:
        setCommitMode(HILDON_IM_COMMIT_BUFFERED);
        return true;
      case HILDON_IM_CONTEXT_REDIRECT_MODE:
        setCommitMode(HILDON_IM_COMMIT_REDIRECT);
        clearSelection();
        return true;
      case HILDON_IM_CONTEXT_SURROUNDING_MODE:
        setCommitMode(HILDON_IM_COMMIT_SURROUNDING);
        return true;
      case HILDON_IM_CONTEXT_PREEDIT_MODE:
        setCommitMode(HILDON_IM_COMMIT_PREEDIT);
        return true;

      // Handle context
      case HILDON_IM_CONTEXT_CONFIRM_SENTENCE_START:
        checkSentenceStart();
        return true;
      case HILDON_IM_CONTEXT_FLUSH_PREEDIT:
        commitPreEditBuffer();
        return true;
      case HILDON_IM_CONTEXT_REQUEST_SURROUNDING:
        sendSurrounding(false);
        return true;
      case HILDON_IM_CONTEXT_LEVEL_UNSTICKY:
        m_mask &= ~(HILDON_IM_LEVEL_STICKY_MASK | HILDON_IM_LEVEL_LOCK_MASK);
        return true;
      case HILDON_IM_CONTEXT_SHIFT_UNSTICKY:
        m_mask &= ~(HILDON_IM_SHIFT_STICKY_MASK | HILDON_IM_SHIFT_LOCK_MASK);
        return true;
      case HILDON_IM_CONTEXT_CANCEL_PREEDIT:
        cancelPreedit();
        return true;
      case HILDON_IM_CONTEXT_REQUEST_SURROUNDING_FULL:
        sendSurrounding(true);
        return true;
      case HILDON_IM_CONTEXT_SPACE_AFTER_COMMIT:
      case HILDON_IM_CONTEXT_NO_SPACE_AFTER_COMMIT:
        m_spaceAfterCommit = (msg->type == HILDON_IM_CONTEXT_SPACE_AFTER_COMMIT);
        return true;

      case HILDON_IM_CONTEXT_WIDGET_CHANGED: {
        return true;
      }
      case HILDON_IM_CONTEXT_ENTER_ON_FOCUS: {
        sendKey(m_currentFocus, Qt::Key_Enter);
        return true;
      }
      case HILDON_IM_CONTEXT_SHIFT_LOCKED:
      case HILDON_IM_CONTEXT_SHIFT_UNLOCKED:
      case HILDON_IM_CONTEXT_LEVEL_LOCKED:
      case HILDON_IM_CONTEXT_LEVEL_UNLOCKED:
        // ignore
        return true;
      default:
        break;
    }
  } else if (msg_atom.hildon_enum == HILDON_IM_SURROUNDING_CONTENT && message_format == HILDON_IM_SURROUNDING_CONTENT_FORMAT) {
    qWarning() << "HIM: x11FilterEvent( _HILDON_IM_SURROUNDING_CONTENT ) is not supported";
  } else if (msg_atom.hildon_enum == HILDON_IM_SURROUNDING && message_format == HILDON_IM_SURROUNDING_FORMAT) {
    const auto * msg = reinterpret_cast<HildonIMSurroundingMessage *>(&event->data);
    setClientCursorLocation(msg->offset_is_relative, msg->cursor_offset );
    return true;
  } else if (msg_atom.hildon_enum == HILDON_IM_LONG_PRESS_SETTINGS) {
    const auto *msg = reinterpret_cast<HildonIMLongPressSettingsMessage *>(&event->data);
    m_long_press_enabled = msg->enable_long_press;
    // m_long_press_timeout = msg->long_press_timeout;  // not used

    if (m_long_press_enabled)
      qDebug() << "long press functionality enabled via system settings";
    else
      qDebug() << "long press functionality disabled via system settings";

    return true;
  }

  return false;
}

void QHildonInputContext::clearSelection() const {
  qDebug() << "HIM: clearSelection()";

  QWidget *w = focusWidget();
  if (!w)
    return;

  int textCursorPos = w->inputMethodQuery(Qt::ImCursorPosition).toInt();
  QString selection = w->inputMethodQuery(Qt::ImCurrentSelection).toString();

  if (selection.isEmpty())
    return;

  //Remove the selection
  QInputMethodEvent e;
  e.setCommitString(selection);
  QApplication::sendEvent(w, &e);

  //Move the cursor backward if the text has been selected from right to left
  if (textCursorPos < m_textCursorPosOnPress){
    QInputMethodEvent _e;
    _e.setCommitString(QString(), -selection.length(),0);
    QApplication::sendEvent(w, &_e);
  }
}

void QHildonInputContext::cancelPreedit() {
  // qDebug() << "HIM: cancelPreedit()";

  QWidget *w = focusWidget();
  if (!w)
    return;

  if (m_preEditBuffer.isEmpty())
    return;
  m_preEditBuffer.clear();

  QInputMethodEvent e;
  QApplication::sendEvent(w, &e);
}

void QHildonInputContext::sendHildonCommand(const HildonIMCommand cmd, const QWidget *widget) const {
  // qDebug() << "sendHildonCommand" << cmd;
  xcb_window_t hildon_im_window = QXcb::findHildonIm();
  if (!hildon_im_window) {
    qWarning() << "sendHildonCommand: could not find hildon_im_window";
    return;
  }

  // std::cerr << "sendHildonCommand window:" << hildon_im_window << std::endl;

  auto *event = QXcb::createMessageEvent();
  if (!event) {
    free(event);
    return;
  }

  event->response_type = XCB_CLIENT_MESSAGE;
  event->format = HILDON_IM_ACTIVATE_FORMAT;
  event->sequence = 0; // XXX: required? we already do calloc
  event->window = hildon_im_window;
  event->type = QXcb::hildon_atom(HILDON_IM_ACTIVATE).xcb_atom;
  auto *msg = reinterpret_cast<HildonIMActivateMessage *>(&event->data.data8[0]);

  if (widget) {
    // @TODO: uhmmm
    const int winId = static_cast<int>(widget->window()->winId());
    msg->input_window = winId;
    msg->app_window = winId;
  } else if (cmd != HILDON_IM_HIDE) {
    qWarning() << "Invalid Hildon Command:" << cmd;
    free(event);
    return;
  }

  if (cmd == HILDON_IM_SETCLIENT || cmd == HILDON_IM_SETNSHOW)
    sendInputMode();

  msg->cmd = cmd;
  msg->trigger = m_triggerMode;

  xcb_send_event(QXcb::CONNECTION, 0, hildon_im_window, 0, reinterpret_cast<const char *>(event));
  xcb_flush(QXcb::CONNECTION); // @TODO: needed?
  free(event);
}

/*! \internal
Ask the client widget to insert the specified text at the cursor
 *  position, by triggering the commit signal on the context
 */
void QHildonInputContext::insertUtf8(int flag, const QString &text) {
  qDebug() << "HIM: insertUtf8(" << flag << ", " << text << ")";

  QWidget *w = focusWidget();
  if (!w)
    return;

  QString cleanText = text;
  if (m_mask & HILDON_IM_SHIFT_LOCK_MASK)
    cleanText = cleanText.toUpper();

  m_lastInternalChange = true;

  // TODO HILDON_IM_AUTOCORRECT is used by the handwriting plugin
  // Writing CiAo in the plugin add Ciao in the widget.
  if (m_options & HILDON_IM_AUTOCORRECT) {
    qWarning() << "HILDON_IM_AUTOCORRECT Not Implemented Yet";
  }

  // Delete suroundings when we are using the m_preEditBuffer.
  //  Eg: For the HandWriting plugin
  if (!m_preEditBuffer.isNull()) {
    // Updates m_preEditBuffer
    if (flag != HILDON_IM_MSG_START) {
      m_preEditBuffer.append(cleanText);
      cleanText = m_preEditBuffer;
    }
  }

  if (m_commitMode == HILDON_IM_COMMIT_PREEDIT) {
    if (m_preEditBuffer.isNull())
      m_preEditBuffer = cleanText;

    // Creating attribute list
    QList<QInputMethodEvent::Attribute> attributes;
    QTextCharFormat textCharFormat;
    textCharFormat.setFontUnderline(true);
    textCharFormat.setBackground(w->palette().highlight());
    textCharFormat.setForeground(w->palette().base());
    attributes << QInputMethodEvent::Attribute(QInputMethodEvent::TextFormat, 0, cleanText.length(), textCharFormat);
    attributes << QInputMethodEvent::Attribute(QInputMethodEvent::Cursor, 0, 1, QVariant());

    QInputMethodEvent e(cleanText, attributes);
    QApplication::sendEvent(w, &e);

    // Reset commit mode
    if (flag == HILDON_IM_MSG_END)
      setCommitMode(m_lastCommitMode, false);
  } else if (isWebView(w)) {
    const QKeySequence keySeq = QKeySequence::fromString(text, QKeySequence::PortableText);
    Qt::Key key;
    if (!keySeq.isEmpty()) {
      int keyInt = keySeq[0]; // QKeySequence holds key codes as integers
      key = static_cast<Qt::Key>(keyInt);
    } else {
      qWarning() << "QWebEngineCore: sending invalid key" << text;
      key = Qt::Key_unknown;
    }

    auto mod = Qt::NoModifier;
    if (m_mask & HILDON_IM_SHIFT_LOCK_MASK)
      mod = Qt::ShiftModifier;

    auto pressEvent = QKeyEvent(QEvent::KeyPress, key, mod, cleanText);
    auto releaseEvent = QKeyEvent(QEvent::KeyRelease, key, mod);

    QApplication::sendEvent(w, &pressEvent);
    QApplication::sendEvent(w, &releaseEvent);
  } else { // commitMode != HILDON_IM_COMMIT_PREEDIT
    QInputMethodEvent e;
    e.setCommitString(cleanText);
    QApplication::sendEvent(w, &e);
  }
}

void QHildonInputContext::sendInputMode() const {
  xcb_window_t hildon_im_window = QXcb::findHildonIm();

  auto *event = static_cast<xcb_client_message_event_t *>(calloc(32, 1));
  if (event == nullptr) {
    qWarning("sendInputMode: could not allocate memory to send event");
    return;
  }

  event->response_type = XCB_CLIENT_MESSAGE;
  event->format = HILDON_IM_INPUT_MODE_FORMAT;
  event->type = QXcb::hildon_atom(HILDON_IM_INPUT_MODE).xcb_atom;
  event->window = hildon_im_window;

  auto *msg = reinterpret_cast<HildonIMInputModeMessage *>(&event->data.data8[0]);

  msg->input_mode = static_cast<HildonGtkInputMode>(m_inputMode);
  msg->default_input_mode = HILDON_GTK_INPUT_MODE_FULL;

  // qDebug() << "sendInputMode()";
  xcb_send_event(QXcb::CONNECTION, 0, hildon_im_window, 0, reinterpret_cast<const char *>(event));
  xcb_flush(QXcb::CONNECTION); // @TODO: flush needed?
  free(event);
}

void QHildonInputContext::updateInputMethodHints() {
  if (!m_currentFocus) {
    m_inputMode = 0;
    return;
  }

  const Qt::InputMethodHints hints = m_currentFocus->inputMethodHints();

  // restrictions
  if ((hints & Qt::ImhExclusiveInputMask) == Qt::ImhDialableCharactersOnly) {
    m_inputMode = HILDON_GTK_INPUT_MODE_TELE;
  } else if (((hints & Qt::ImhExclusiveInputMask) == (Qt::ImhDigitsOnly | Qt::ImhUppercaseOnly)) ||
             ((hints & Qt::ImhExclusiveInputMask) == (Qt::ImhDigitsOnly | Qt::ImhLowercaseOnly))) {
    m_inputMode = HILDON_GTK_INPUT_MODE_ALPHA;
  } else if ((hints & Qt::ImhExclusiveInputMask) == Qt::ImhDigitsOnly) {
    m_inputMode = HILDON_GTK_INPUT_MODE_NUMERIC;
  } else if (((hints & Qt::ImhExclusiveInputMask) == Qt::ImhFormattedNumbersOnly) ||
             ((hints & Qt::ImhExclusiveInputMask) == (Qt::ImhFormattedNumbersOnly | Qt::ImhDigitsOnly))) {
    m_inputMode = HILDON_GTK_INPUT_MODE_NUMERIC | HILDON_GTK_INPUT_MODE_SPECIAL;
  } else {
    m_inputMode = HILDON_GTK_INPUT_MODE_FULL;
  }

  bool isAutoCapable = (hints & (Qt::ImhExclusiveInputMask | Qt::ImhNoAutoUppercase)) == 0;
  bool isPredictive = (hints & (Qt::ImhDigitsOnly | Qt::ImhFormattedNumbersOnly | Qt::ImhUppercaseOnly |
                                Qt::ImhLowercaseOnly | Qt::ImhDialableCharactersOnly | Qt::ImhNoPredictiveText)) == 0;

  // behavior flags
  if (hints & Qt::ImhHiddenText) {
    m_inputMode |= HILDON_GTK_INPUT_MODE_INVISIBLE;
  } else {
    // no auto upper case or predictive text for passwords
    if (isAutoCapable)
      m_inputMode |= HILDON_GTK_INPUT_MODE_AUTOCAP;
    if (isPredictive)
      m_inputMode |= HILDON_GTK_INPUT_MODE_DICTIONARY;
  }

  if(hints & Qt::ImhMultiLine) {
    m_inputMode |= HILDON_GTK_INPUT_MODE_MULTILINE;
  }

#ifdef DEBUG
  printf("updateInputMethodHints: mapped hint: 0x%x to mode: 0x%x\n", static_cast<int>(hints), m_inputMode);
#endif
}

void QHildonInputContext::setFocusObject(QObject *object) {
  const auto w = qobject_cast<QWidget *>(object);
  if (!w) {
    // qDebug() << "Focus cleared.";
    return;
  }

  const bool is_quickview = isQuickView(w);
  const bool is_input = w->inherits("QLineEdit") || w->inherits("QTextEdit") || w->inherits("QPlainTextEdit") || isWebView(w);
  QString object_name = object->objectName();
  if (object_name.isEmpty())
    object_name = object->metaObject()->className();

  if (!is_input) {
    qDebug() << "skipping widget" << object_name << "; not input";
    return;
  }

  // As soon as the virtual keyboard is mapped by the X11 server,
  // it is also activated, which essentially steals our focus.
  // The same happens for the symbol picker.
  // This is a bug in the HIM, that we try to work around here.
  // qDebug() << "Focus set on object:" << object_name;
  m_currentFocus = w;

  // Workaround for the GraphicsView.
  // In case of a Widget inside a GraphicsViewProxyWidget we need to remember
  // that it had the focus
  // @TODO
  // m_realFocus = resolveFocusWidget(w);

  QPlatformInputContext::setFocusObject(object);
  updateInputMethodHints();
  sendHildonCommand(HILDON_IM_SETCLIENT, w);
}

void QHildonInputContext::sendSurrounding(bool sendAllContents) {
  QWidget *w = focusWidget();
  if (!w) {
    qWarning() << "sendSurrounding: bad widget";
    return;
  }

  xcb_window_t hildon_im_window = QXcb::findHildonIm();
  if (!hildon_im_window) {
    qWarning() << "sendSurrounding: could not find hildon_im_window";
    return;
  }

  QString surrounding;
  int cpos;
  if (sendAllContents) {
    // Qt::ImSurrounding only returns the current block

    if (const auto te = qobject_cast<QTextEdit *>(w)) {
      surrounding = te->toPlainText();
      cpos = te->textCursor().position();
    } else if (const auto *pte = qobject_cast<QPlainTextEdit *>(w)) {
      surrounding = pte->toPlainText();
      cpos = pte->textCursor().position();
    } else if (const QGraphicsObject *declarativeTextEdit = qDeclarativeTextEdit_cast(w)) {
      surrounding = declarativeTextEdit->property("text").toString();
      cpos = declarativeTextEdit->property("cursorPosition").toInt();
    } else {
      surrounding = w->inputMethodQuery(Qt::ImSurroundingText).toString();
      cpos = w->inputMethodQuery(Qt::ImCursorPosition).toInt();
    }
  } else {
    surrounding = w->inputMethodQuery(Qt::ImSurroundingText).toString();
    cpos = w->inputMethodQuery(Qt::ImCursorPosition).toInt();
  }

  if (surrounding.isEmpty())
    cpos = 0;

  // Split surrounding context into parts that are small enough to send in a X11 message
  const QByteArray ba = surrounding.toUtf8();
  bool firstPart = true;
  int offset = 0;

  while (firstPart || (offset < ba.size())) {
    auto *event = QXcb::createMessageEvent();
    if (!event) {
      return;
    }

    event->response_type = XCB_CLIENT_MESSAGE;
    event->sequence = 0;

    auto *msg = reinterpret_cast<HildonIMSurroundingContentMessage *>(&event->data.data8[0]);
    // this call will take care of adding the trailing '\0' for surrounding string
    event->type = QXcb::hildon_atom(HILDON_IM_SURROUNDING_CONTENT).xcb_atom;
    event->format = HILDON_IM_SURROUNDING_CONTENT_FORMAT;

    const int len = qMin(ba.size() - offset, static_cast<int>(HILDON_IM_CLIENT_MESSAGE_BUFFER_SIZE) - 1);
    memcpy(msg->surrounding, ba.constData() + offset, len);
    offset += len;

    if (firstPart)
      msg->msg_flag = HILDON_IM_MSG_START;
    else if (offset == ba.size())
      msg->msg_flag = HILDON_IM_MSG_END;
    else
      msg->msg_flag = HILDON_IM_MSG_CONTINUE;

    event->window = hildon_im_window;
    xcb_send_event(QXcb::CONNECTION, 0, hildon_im_window, 0, reinterpret_cast<const char *>(event));
    xcb_flush(QXcb::CONNECTION);
    free(event);
    firstPart = false;
  }

  auto *event = QXcb::createMessageEvent();
  if (!event) {
    free(event);
    return;
  }

  event->response_type = XCB_CLIENT_MESSAGE;
  event->sequence = 0;
  event->window = hildon_im_window;

  // Send the cursor offset in the surrounding
  event->type = QXcb::hildon_atom(HILDON_IM_SURROUNDING).xcb_atom;
  event->format = HILDON_IM_SURROUNDING_FORMAT;

  auto* msg_cursor = reinterpret_cast<HildonIMSurroundingMessage *>(&event->data.data8[0]);
  msg_cursor->commit_mode = m_commitMode;
  msg_cursor->cursor_offset = cpos;

  xcb_send_event(QXcb::CONNECTION, 0, hildon_im_window, 0, reinterpret_cast<const char *>(event));
  xcb_flush(QXcb::CONNECTION);
  free(event);
}

// void QHildonInputContext::showSoftKeyboard() {
//   // Hacky fix for the misbehaving QGraphicsProxyWidget:
//   // we do not get any notification if the input focus changes to another
//   // widget inside a single QGraphicsProxyWidget
//   // @TODO: actually fix
//   // QWidget *newFocus = resolveFocusWidget(QInputContext::focusWidget());
//   // if (realFocus && (newFocus != realFocus)) {
//   //   cancelPreedit();
//   //   m_longPressKeyEvent.reset(0);
//   //   m_longPressTimer->stop();
//   //   realFocus = newFocus;
//   //   updateInputMethodHints();
//   // }
//   // sendHildonCommand(HILDON_IM_SETNSHOW, QInputContext::focusWidget());
// }

void QHildonInputContext::reset() {
  qDebug() << "HIM: reset()";

  cancelPreedit();

  m_mask = 0;
  m_lastInternalChange = false;
  m_combiningChar = m_plainCombiningChar = QChar();

  if (m_currentFocus) {
    sendHildonCommand(HILDON_IM_CLEAR, m_currentFocus);
  }

  updateInputMethodHints();
}

void QHildonInputContext::showInputPanel() {
  // qDebug() << "QHildonInputContext::showInputPanel";
  if (!m_currentFocus)
    return;

  m_triggerMode = HILDON_IM_TRIGGER_FINGER;
  sendHildonCommand(HILDON_IM_SETNSHOW, m_currentFocus);
}

void QHildonInputContext::hideInputPanel() {
  // unfortunately we cannot use this because as
  // soon as the virtual keyboard is mapped by the X11 server,
  // it is also activated, which steals our focus and that
  // causes this function to immediately be called
  // sendHildonCommand(HILDON_IM_HIDE)
}

void QHildonInputContext::setCommitMode(HildonIMCommitMode mode, bool clearPreEdit) {
  if (m_commitMode != mode) {
    if (clearPreEdit)
      m_preEditBuffer.clear();
    m_lastCommitMode = m_commitMode;
  }

  m_commitMode = mode;
}

// CONTEXT
/*! \internal
Updates the IM with the autocap state at the active cursor position
 */
void QHildonInputContext::checkSentenceStart() {
  // qDebug() << "HIM: checkSentenceStart()";

  if (!(m_options & HILDON_IM_AUTOCASE))
    return;

  QWidget *w = focusWidget();
  if (!w)
    return;

  if ((m_inputMode & (HILDON_GTK_INPUT_MODE_ALPHA | HILDON_GTK_INPUT_MODE_AUTOCAP)) !=
      (HILDON_GTK_INPUT_MODE_ALPHA | HILDON_GTK_INPUT_MODE_AUTOCAP)) {
    // If autocap is off, but the mode contains alpha, send autocap message.
    // The important part is that when entering a numerical entry the autocap
    // is not defined, and the plugin sets the mode appropriate for the language */
    if (m_inputMode & HILDON_GTK_INPUT_MODE_ALPHA) {
      m_autoUpper = false;
      sendHildonCommand(HILDON_IM_SHIFT_UNSTICKY, w);
    }
    return;
  }

  if (m_inputMode & HILDON_GTK_INPUT_MODE_INVISIBLE) {
    // no autocap for passwords
    m_autoUpper = false;
    sendHildonCommand(HILDON_IM_SHIFT_UNSTICKY, w);
  }

  int cpos = w->inputMethodQuery(Qt::ImCursorPosition).toInt();
  QString analyze;

  // Improve performance: only analyze 10 chars before the cursor
  if (cpos) {
    constexpr int analyzeCount = 10;
    analyze = w->inputMethodQuery(Qt::ImSurroundingText)
                  .toString()
                  .mid(qMax(cpos - analyzeCount, 0), qMin(cpos, analyzeCount));
  }

  int spaces = 0;

  while (spaces < analyze.length()) {
    if (analyze.at(analyze.length() - spaces - 1).isSpace())
      spaces++;
    else
      break;
  }

  // not very nice, but QTextBoundaryFinder doesn't really work here
  static const QString punctuation = QLatin1String(".!?\xa1\xbf"); // spanish inverted ! and ?

  if (!cpos || analyze.length() == spaces ||
      (spaces && punctuation.contains(analyze.at(analyze.length() - spaces - 1)))) {
    m_autoUpper = true;
    sendHildonCommand(HILDON_IM_SHIFT_STICKY, w);
  } else {
    m_autoUpper = false;
    sendHildonCommand(HILDON_IM_SHIFT_UNSTICKY, w);
  }
}

void QHildonInputContext::setMaskState(int *mask, HildonIMInternalModifierMask lock_mask,
                                       const HildonIMInternalModifierMask sticky_mask,
                                       const bool was_press_and_release) const {
  // LOGMESSAGE3("setMaskState", lock_mask, sticky_mask)
  // LOGMESSAGE3(" - ", "mask=", *mask)

  /* Locking Fn is disabled in TELE and NUMERIC */
  if (!(m_inputMode & HILDON_GTK_INPUT_MODE_ALPHA) && !(m_inputMode & HILDON_GTK_INPUT_MODE_HEXA) &&
      ((m_inputMode & HILDON_GTK_INPUT_MODE_TELE) || (m_inputMode & HILDON_GTK_INPUT_MODE_NUMERIC))) {
    if (*mask & lock_mask) {
      /* already locked, remove lock and set it to sticky */
      *mask &= ~(lock_mask | sticky_mask);
      *mask |= sticky_mask;
    } else if (*mask & sticky_mask) {
      /* the key is already sticky, it's fine */
    } else if (was_press_and_release) {
      /* Pressing the key for the first time stickies the key for one character,
       * but only if no characters were entered while holding the key down */
      *mask |= sticky_mask;
    }
    return;
  }

  if (*mask & lock_mask) {
    /* Pressing the key while already locked clears the state */
    if (lock_mask & HILDON_IM_SHIFT_LOCK_MASK)
      sendHildonCommand(HILDON_IM_SHIFT_UNLOCKED, m_currentFocus);
    else if (lock_mask & HILDON_IM_LEVEL_LOCK_MASK)
      sendHildonCommand(HILDON_IM_MOD_UNLOCKED, m_currentFocus);

    *mask &= ~(lock_mask | sticky_mask);
  } else if (*mask & sticky_mask) {
    /* When the key is already sticky, a second press locks the key */
    *mask |= lock_mask;

    if (lock_mask & HILDON_IM_SHIFT_LOCK_MASK)
      sendHildonCommand(HILDON_IM_SHIFT_LOCKED, m_currentFocus);
    else if (lock_mask & HILDON_IM_LEVEL_LOCK_MASK)
      sendHildonCommand(HILDON_IM_MOD_LOCKED, m_currentFocus);
  } else if (was_press_and_release) {
    /* Pressing the key for the first time stickies the key for one character,
     * but only if no characters were entered while holding the key down */
    *mask |= sticky_mask;
  }
}

/*! \internal
In redirect mode we use a proxy widget (fullscreen vkb). When the cursor position
 *  changes there, the HIM update the cursor position in the client (Qt application)
 */
void QHildonInputContext::setClientCursorLocation(const bool offsetIsRelative, int cursorOffset) {
  qDebug() << "HIM: setClientCursorLocation(" << offsetIsRelative << ", " << cursorOffset<< ")";

  QWidget *w = focusWidget();
  if (!w)
    return;

  if (offsetIsRelative)
    cursorOffset += w->inputMethodQuery(Qt::ImCursorPosition).toInt();

  QList<QInputMethodEvent::Attribute> attributes;
  attributes << QInputMethodEvent::Attribute(QInputMethodEvent::Selection, cursorOffset, 0, QVariant());

  QInputMethodEvent e(QString(), attributes);
  QApplication::sendEvent(w, &e);
}

void QHildonInputContext::commitPreEditBuffer() {
  qDebug() << "HIM: commitPreeditBuffer()";

  QWidget *w = focusWidget();
  if (!w)
    return;

  QInputMethodEvent e;
  if (m_spaceAfterCommit)
    e.setCommitString(m_preEditBuffer + QLatin1Char(' '));
  else
    e.setCommitString(m_preEditBuffer);

  QApplication::sendEvent(w, &e);
  m_preEditBuffer.clear();
}

/*! Sends the key as a spontaneous event.
 */
void QHildonInputContext::sendKey(QWidget *keywidget, int qtCode) {
  const QPointer guard = keywidget;

  xcb_keysym_t keysym = XCB_NO_SYMBOL;
  int keycode;

  switch (qtCode) {
    case Qt::Key_Enter:
      keycode = 36;
      break;
    case Qt::Key_Tab:
      keycode = 66;
      break;
    case Qt::Key_Backspace:
      keycode = 22;
      break;
    case Qt::Key_Left:
      keycode = 116;
      break;
    case Qt::Key_Right:
      keycode = 114;
      break;
    default:
      qDebug("HIM: sendKey() keycode %d not allowed", qtCode);
      return;
  }

  keysym = QXcb::XKeycodeToKeysym(keycode);

  QKeyEvent click(QEvent::KeyPress, qtCode, Qt::NoModifier, keycode, keysym, 0, QString(), false, 1);
  qt_sendSpontaneousEvent(keywidget, &click);

  // in case the widget was destroyed when the key went down
  if (guard.isNull())
    return;

  QKeyEvent release(QEvent::KeyRelease, qtCode, Qt::NoModifier, keycode, keysym, 0, QString(), false, 1);
  qt_sendSpontaneousEvent(keywidget, &release);
}

/*!
 */
void QHildonInputContext::answerClipboardSelectionQuery(const QWidget *widget) {
  bool hasSelection = !widget->inputMethodQuery(Qt::ImCurrentSelection).toString().isEmpty();

  xcb_window_t hildon_im_window = QXcb::findHildonIm();
  if (!hildon_im_window) {
    qWarning() << "sendHildonCommand: could not find hildon_im_window";
    return;
  }

  auto *event = QXcb::createMessageEvent();
  if (!event) {
    free(event);
    return;
  }

  event->response_type = XCB_CLIENT_MESSAGE;
  event->format = HILDON_IM_CLIPBOARD_SELECTION_REPLY_FORMAT;
  event->sequence = 0;
  event->window = hildon_im_window;
  event->type = QXcb::hildon_atom(HILDON_IM_CLIPBOARD_SELECTION_REPLY).xcb_atom;
  event->data.data32[0] = hasSelection;  // @TODO: test if this works

  xcb_send_event(QXcb::CONNECTION, 0, hildon_im_window, 0, reinterpret_cast<const char *>(event));
  xcb_flush(QXcb::CONNECTION);
  free(event);
}

bool QHildonInputContext::qt_sendSpontaneousEvent(QObject *receiver, QEvent *event) {
  return QCoreApplication::sendEvent(receiver, event);
}

QGraphicsObject* QHildonInputContext::qDeclarativeTextEdit_cast(QWidget *w) {
  if (const auto *view = qobject_cast<QGraphicsView *>(w)) {
    if (auto *item = qgraphicsitem_cast<QGraphicsObject *>(view->scene()->focusItem())) {
      if (item->inherits("QDeclarativeTextEdit"))
        return item;
    }
  }
  return nullptr;
}

void QHildonInputContext::deadKeyToUnicodeCombiningChar(int qtkeycode, QChar &combiningChar, QChar &plainChar) {
  plainChar = m_combiningChar = QChar();

  switch (qtkeycode) {
    case Qt::Key_Dead_Grave:            plainChar = QChar(0x0060); m_combiningChar = QChar(0x0300); break;
    case Qt::Key_Dead_Acute:            plainChar = QChar(0x00b4); m_combiningChar = QChar(0x0301); break;
    case Qt::Key_Dead_Circumflex:       plainChar = QChar(0x005e); m_combiningChar = QChar(0x0302); break;
    case Qt::Key_Dead_Tilde:            plainChar = QChar(0x007e); m_combiningChar = QChar(0x0303); break;
    case Qt::Key_Dead_Macron:           plainChar = QChar(0x00af); m_combiningChar = QChar(0x0304); break;
    case Qt::Key_Dead_Breve:            plainChar = QChar(0x02d8); m_combiningChar = QChar(0x0306); break;
    case Qt::Key_Dead_Abovedot:         plainChar = QChar(0x02d9); m_combiningChar = QChar(0x0307); break;
    case Qt::Key_Dead_Diaeresis:        plainChar = QChar(0x00a8); m_combiningChar = QChar(0x0308); break;
    case Qt::Key_Dead_Abovering:        plainChar = QChar(0x00b0); m_combiningChar = QChar(0x030a); break;
    case Qt::Key_Dead_Doubleacute:      plainChar = QChar(0x0022); m_combiningChar = QChar(0x030b); break;
    case Qt::Key_Dead_Caron:            plainChar = QChar(0x02c7); m_combiningChar = QChar(0x030c); break;
    case Qt::Key_Dead_Cedilla:          plainChar = QChar(0x00b8); m_combiningChar = QChar(0x0327); break;
    case Qt::Key_Dead_Ogonek:           plainChar = QChar(0x02db); m_combiningChar = QChar(0x0328); break;
    case Qt::Key_Dead_Iota:             break; // Cannot be combined
    case Qt::Key_Dead_Voiced_Sound:     break; // Cannot be combined
    case Qt::Key_Dead_Semivoiced_Sound: break; // Cannot be combined
    case Qt::Key_Dead_Belowdot:         plainChar = QChar(0x02d4); m_combiningChar = QChar(0x0323); break;
    case Qt::Key_Dead_Hook:             plainChar = QChar(0x02c0); m_combiningChar = QChar(0x0309); break;
    case Qt::Key_Dead_Horn:             m_combiningChar = QChar(0x031b); break; // no plain char
    default:                            break; // unknown dead key
  }
}

void QHildonInputContext::sendKeyEvent(QWidget *widget, QEvent::Type type, uint state, uint keyval, quint16 keycode) {
  xcb_window_t hildon_im_window = QXcb::findHildonIm();
  if (!hildon_im_window)
    return;

  auto *event = static_cast<xcb_client_message_event_t *>(calloc(32, 1));
  if (!event) {
    qWarning("sendKeyEvent: could not allocate memory to send event");
    return;
  }

  event->response_type = XCB_CLIENT_MESSAGE;
  event->format = HILDON_IM_KEY_EVENT_FORMAT;
  event->type = QXcb::hildon_atom(HILDON_IM_KEY_EVENT).xcb_atom;
  event->window = hildon_im_window;

  auto *msg = reinterpret_cast<HildonIMKeyEventMessage *>(&event->data.data32[0]);
  const int winId = static_cast<int>(widget->window()->winId());
  msg->input_window = winId;
  msg->state = state;
  msg->keyval = keyval;
  msg->hardware_keycode = keycode;

  switch (type) {
    case QEvent::KeyPress:   msg->type = XCB_KEY_PRESS; break;
    case QEvent::KeyRelease: msg->type = XCB_KEY_RELEASE; break;
    default:
      qWarning("sendKeyEvent: unsupported QEvent type");
    free(event);
    return;
  }

  xcb_send_event(QXcb::CONNECTION, 0, hildon_im_window, XCB_EVENT_MASK_NO_EVENT, reinterpret_cast<const char *>(event));
  xcb_flush(QXcb::CONNECTION);
  free(event);
}

QHildonInputContext::~QHildonInputContext() {
  sendHildonCommand(HILDON_IM_HIDE);
}
