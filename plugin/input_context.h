#pragma once
#include <QObject>
#include <QTimer>
#include <QPointer>
#include <QApplication>
#include <QCoreApplication>
#include <QEvent>
#include <QDebug>
#include <QtGlobal>
#include <QKeyEvent>
#include <QInputMethodEvent>
#include <QTextFormat>
#include <QTextEdit>
#include <QPlainTextEdit>
#include <QGraphicsObject>
#include <QClipboard>
#include <QGraphicsView>

#include <qpa/qplatforminputcontext.h>

#include "event_filter.h"
#include "utils-hildon.h"

// an evil hack to quickly make a KeyRelease from a KeyPress event
class QMaemoKeyEvent : public QKeyEvent {
  public:
    using QKeyEvent::QKeyEvent;
    void release() {
      t = QEvent::KeyRelease;
    }
};

class QHildonInputContext : public QPlatformInputContext {
public:
  QHildonInputContext();
  void sendHildonCommand(HildonIMCommand cmd, const QWidget *widget = nullptr) const;
  bool parseHildonCommand(xcb_client_message_event_t *event);

  // void showSoftKeyboard();
  void showInputPanel() override;
  void hideInputPanel() override;
  void reset() override;
  static void sendKeyEvent(QWidget *widget, QEvent::Type type, uint state, uint keyval, quint16 keycode);
  ~QHildonInputContext() override;

  bool is_gui = false; // Qt app is GUI or console?
  // bool show_again = true;

  void setFocusObject(QObject *object) override;
  [[nodiscard]] bool isValid() const override { return true; }
  bool filterKey(QWidget *keywidget, const QKeyEvent *event, bool isLongPress);

protected:
  bool filterEvent(const QEvent *event) override;
  void update(Qt::InputMethodQueries) override;

private slots:
  void onLongPressDetected();
private:
  [[nodiscard]] QWidget* focusWidget() const { return m_currentFocus; }
  void insertUtf8(int flag, const QString& text);
  void cancelPreedit();
  void checkSentenceStart();
  void commitPreEditBuffer();
  void clearSelection() const;
  void sendSurrounding(bool sendAllContents = false);
  void sendInputMode() const;
  void setClientCursorLocation(bool offsetIsRelative, int cursorOffset);
  void setCommitMode(HildonIMCommitMode mode, bool clearPreEdit = true);
  void setMaskState(int *mask,
    HildonIMInternalModifierMask lock_mask,
    HildonIMInternalModifierMask sticky_mask,
    bool was_press_and_release) const;
  void updateInputMethodHints();
  static bool isWebView(const QWidget* w) {
    const QString name = w->metaObject()->className();
    return name == "QtWebEngineCore::RenderWidgetHostViewQtDelegateWidget";
  }
  static bool isQuickView(const QWidget* w) {
    const QString name = w->metaObject()->className();
    return name == "QQuickWidget";
  }
private:
  static void sendKey(QWidget *keywidget, int qtCode);
  static bool qt_sendSpontaneousEvent(QObject *receiver, QEvent *event);
  static QGraphicsObject* qDeclarativeTextEdit_cast(QWidget *w);
  static void answerClipboardSelectionQuery(const QWidget *widget);
  void deadKeyToUnicodeCombiningChar(int qtkeycode, QChar &combiningChar, QChar &plainChar);
private slots:
  void onLongPressResetState();
private:
  QHildonEventFilter *m_eventFilter;
  uint32_t m_inputMode = 0;
  QWidget* m_currentFocus = nullptr;
  QWidget* m_lastFocus = nullptr;
  QWidget* m_lastKeyWidget = nullptr;
  QString m_lastCommitString;
  bool m_lastInternalChange;
  int m_mask;
  int m_options;
  int m_textCursorPosOnPress;  //position of the cursor in the surrounding text at the last TabletPress event
  bool m_autoUpper;
  bool lastInternalChange;
  bool m_spaceAfterCommit;
  int m_lastQtKeyCode;

  QChar m_combiningChar;      // Unicode representation of the dead key (combining)
  QChar m_plainCombiningChar; // Unicode representation of the dead key (plain)

  QString m_preEditBuffer;

  HildonIMTrigger m_triggerMode = HILDON_IM_TRIGGER_KEYBOARD;
  HildonIMCommitMode m_commitMode;
  HildonIMCommitMode m_lastCommitMode;

  // long press
  quint32 lastRepeatedKeycode = 0;
  bool m_long_press_enabled = false;  // Maemo Leste settings -> Text Input -> tein_fi_settings_kbd_long_press
  uint16_t m_long_press_timeout = 600;
  bool m_long_press_committed = false;
  QTimer* m_long_press_hold_cancel_timer;
  int m_long_press_current_keycode = 0;
  // keep track of key release during long_press mode - one of them is wrongly emitted. This helps with bookkeeping for state reset.
  int m_long_press_release_counter = 0;
};
