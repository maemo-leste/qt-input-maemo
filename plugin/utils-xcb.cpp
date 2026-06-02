#include "utils-xcb.h"
#include "utils-hildon.h"
#include "xcbkeys.h"

#include "keymapper.h"

namespace QXcb {
  // extern
  xcb_connection_t* CONNECTION = nullptr;

  xcb_window_t findHildonIm() {
    xcb_window_t result = 0;
    const auto root_window = static_cast<xcb_window_t>(QX11Info::appRootWindow(-1));

    // still have app window?
    if (root_window == 0)
      return result;

    // still have a valid XCB connection?
    if (CONNECTION == nullptr || xcb_connection_has_error(CONNECTION)) {
      qWarning("Failed to connect to X server");
      return result;
    }

    const xcb_get_property_cookie_t prop_cookie = xcb_get_property(
        CONNECTION, 0, root_window, hildon_atom(HILDON_IM_WINDOW).xcb_atom, XCB_GET_PROPERTY_TYPE_ANY, 0, 1);
    xcb_get_property_reply_t *prop_reply = xcb_get_property_reply(CONNECTION, prop_cookie, nullptr);

    if (!prop_reply) {
      qWarning() << "empty prop_reply";
      return result;
    }

    xcb_window_t *prop_ret = nullptr;
    if (prop_reply->value_len > 0 && prop_reply->type == XCB_ATOM_WINDOW &&
        prop_reply->format == HILDON_IM_WINDOW_ID_FORMAT) {
      const int length = xcb_get_property_value_length(prop_reply);
      prop_ret = static_cast<xcb_window_t *>(malloc(length));
      if (prop_ret) {
        memcpy(prop_ret, xcb_get_property_value(prop_reply), length);
        result = *prop_ret;
      }
    }

    free(prop_reply);
    if (result == 0) {
      qWarning("QHildonInputContext: Unable to get the Hildon IM window id");
      free(prop_ret);
    }

    // qDebug() << "got hildon IM window id" << result;
    return result;
  }

  xcb_keysym_t XKeycodeToKeysym(const int keycode) {
    const xcb_setup_t *setup = xcb_get_setup(CONNECTION);
    xcb_generic_error_t *error = nullptr;

    const int mincode = setup->min_keycode;
    const int maxcode = setup->max_keycode;

    const xcb_get_keyboard_mapping_cookie_t cookie = xcb_get_keyboard_mapping(CONNECTION, mincode, maxcode - mincode + 1);
    xcb_get_keyboard_mapping_reply_t *reply = xcb_get_keyboard_mapping_reply(CONNECTION, cookie, &error);
    if (error || !reply) {
      qWarning("xcb_get_keyboard_mapping_reply failed");
      return 0;
    }

    return xcb_keycode_to_keysym(setup, reply, keycode);
  }

  void initialiseHildonAtoms() {
    xcb_intern_atom_cookie_t cookies[HILDON_IM_NUM_ATOMS];
    int i = 0;
    for(i = 0; i < HILDON_IM_NUM_ATOMS; ++i) {
      QString name = hildonAtomNames.at(i);
      name = "_" + name;
      cookies[i] = xcb_intern_atom(CONNECTION, false, name.length(), name.toStdString().c_str());
    }

    for (i = 0; i < HILDON_IM_NUM_ATOMS; ++i) {
      xcb_intern_atom_reply_t *reply = xcb_intern_atom_reply(CONNECTION, cookies[i], nullptr);
      QHildonIMAtom atom;
      atom.name = hildonAtomNames.at(i);
      atom.hildon_enum = static_cast<HildonIMAtom>(i);
      atom.xcb_atom = reply->atom;
      HILDON_ATOM_MAP[reply->atom] = atom;
      free(reply);
    }

    Q_ASSERT(i == HILDON_IM_NUM_ATOMS);
  }

  void initialiseHildonComEnums() {
    for (int i = 0; i < hildonComNames.length(); ++i) {
      const QString& name = hildonComNames.at(i);
      QHildonIMCom com;
      com.name = name;
      com.value = static_cast<HildonIMCommunication>(i);
      HILDON_COM_MAP[i] = com;
    }
  }

  xcb_keysym_t getKeySymForLevel(xcb_keycode_t keycode, int level) {
	    if (!CONNECTION)
	      return XCB_NO_SYMBOL;

	    xcb_key_symbols_t *symbols = xcb_key_symbols_alloc(CONNECTION);
	    if (!symbols)
	      return XCB_NO_SYMBOL;

	    xcb_keysym_t ks = xcb_key_symbols_get_keysym(symbols, keycode, level);

	    xcb_key_symbols_free(symbols);
	    return ks;
	  }

	  QString translateKeySym(xcb_keysym_t keysym,
	                           uint xmodifiers,
	                           int &code,
	                           Qt::KeyboardModifiers &modifiers,
	                           QByteArray &chars,
	                           int &count)
	  {
	    // all keysyms smaller than 0xff00 are keys that can be mapped to unicode chars
	    QChar converted;

	    if (count == 0 && keysym < 0xff00) {
	      unsigned char byte3 = static_cast<unsigned char>(keysym >> 8);

	      switch (byte3) {
	        case 0: // Latin 1
	        case 1: // Latin 2
	        case 2: // Latin 3
	        case 3: // Latin 4
	        case 5: // Arabic
	        case 12: // Hebrew
	        case 13: // Thai
	        case 4: // Kana
	        case 6: // Cyrillic
	        case 7: // Greek
	        case 8: // Technical
	        case 9: // Special
	        case 10: // Publishing
	        case 11: // APL
	        case 14: // Korean
	          if (chars.isEmpty())
	            chars.resize(1);
	          chars[0] = static_cast<char>(keysym & 0xff);
	          count++;
	          converted = QChar(chars[0]);
	          break;
	        case 0x20:
	          if (keysym >= 0x20a0 && keysym <= 0x20ac) {
	            if (chars.isEmpty())
	              chars.resize(1);
	            chars[0] = static_cast<char>(keysym & 0xff);
	            count++;
	            converted = QChar(keysym);
	          }
	          break;
	        default:
	          break;
	      }
	    } else if (keysym >= 0x1000000 && keysym <= 0x100ffff) {
	      converted = QChar(static_cast<ushort>(keysym - 0x1000000));
	    }

	    if (count < static_cast<int>(chars.size()) - 1)
	      chars[count] = '\0';

	    QString text;
	    if (converted.unicode() != 0x0) {
	      text = converted;
	    } else if (!chars.isEmpty()) {
	      text = QString::fromLatin1(chars.constData(), count);
	    }

	    modifiers = translateModifiers(xmodifiers);

	    if (keysym < 128 || (keysym < 256 && text.length() == 1)) {
	      code = isprint(static_cast<int>(keysym)) ? toupper(static_cast<int>(keysym)) : 0;
	    } else if (keysym >= XK_F1 && keysym <= XK_F35) {
	      code = Qt::Key_F1 + (keysym - XK_F1);
	    } else if (keysym >= XK_KP_Space && keysym <= XK_KP_9) {
	      if (keysym >= XK_KP_0) {
	        code = Qt::Key_0 + (keysym - XK_KP_0);
	      } else {
	        code = translateKeySym(keysym);
	      }
	      modifiers |= Qt::KeypadModifier;
	    } else if (text.length() == 1 &&
	               text[0].unicode() > 0x1f &&
	               text[0].unicode() != 0x7f &&
	               !(keysym >= XK_dead_grave && keysym <= XK_dead_horn)) {
	      code = text[0].toUpper().unicode();
	    } else {
	      code = translateKeySym(keysym);
	      if (code == Qt::Key_Tab && (modifiers & Qt::ShiftModifier)) {
	        code = Qt::Key_Backtab;
	        text.clear();
	      }
	    }

	    return text;
	  }

	  int translateKeySym(xcb_keysym_t key) {
	    int code = -1;
	    int i = 0;
	    while (KeyTbl[i]) {
	      if (key == KeyTbl[i]) {
	        code = (int)KeyTbl[i+1];
	        break;
	      }
	      i += 2;
	    }

	    if (qt_meta_mask) {
	      if (qt_meta_mask == qt_super_mask && (code == Qt::Key_Super_L || code == Qt::Key_Super_R)) {
	        code = Qt::Key_Meta;
	      } else if (qt_meta_mask == qt_hyper_mask && (code == Qt::Key_Hyper_L || code == Qt::Key_Hyper_R)) {
	        code = Qt::Key_Meta;
	      }
	    }

	    return code;
	  }

	  QString maemo5TranslateKeySym(KeySym keysym) {
	    uint xmodifiers = 0;
	    int code = 0;
	    Qt::KeyboardModifiers modifiers = Qt::NoModifier;
	    QByteArray chars;
	    int count = 0;

	    return translateKeySym(keysym, xmodifiers, code, modifiers, chars, count);
	  }

	  QChar keysymToUnicode(unsigned char byte3, unsigned char byte4) {
	    switch (byte3) {
	      case 0x04:
	        // katakana
	        if (byte4 > 0xa0 && byte4 < 0xe0)
	          return {katakanaKeysymsToUnicode[byte4 - 0xa0]};
	        else if (byte4 == 0x7e)
	          return QChar(0x203e); // Overline
	        break;
	      case 0x06:
	        // russian, use lookup table
	        if (byte4 > 0xa0)
	          return {cyrillicKeysymsToUnicode[byte4 - 0xa0]};
	        break;
	      case 0x07:
	        // greek
	        if (byte4 > 0xa0)
	          return {greekKeysymsToUnicode[byte4 - 0xa0]};
	        break;
	      case 0x08:
	        // technical
	        if (byte4 > 0xa0)
	          return {technicalKeysymsToUnicode[byte4 - 0xa0]};
	        break;
	      case 0x09:
	        // special
	        if (byte4 >= 0xe0)
	          return {specialKeysymsToUnicode[byte4 - 0xe0]};
	        break;
	      case 0x0a:
	        // publishing
	        if (byte4 > 0xa0)
	          return {publishingKeysymsToUnicode[byte4 - 0xa0]};
	        break;
	      case 0x0b:
	        // APL
	        if (byte4 > 0xa0)
	          return {aplKeysymsToUnicode[byte4 - 0xa0]};
	        break;
	      case 0x0e:
	        // Korean
	        if (byte4 > 0xa0)
	          return {koreanKeysymsToUnicode[byte4 - 0xa0]};
	        break;
	      default:
	        break;
	    }
	    return QChar(0x0);
	  }

	QString translateKeycodeAndState(xcb_keycode_t key,
	                                 uint state,
	                                 xkb_keysym_t &keysym)
	{
	  QString result;
	  if (keysym != XKB_KEY_NoSymbol)
	    result = maemo5TranslateKeySym(keysym);

	  return result;
  }
}
