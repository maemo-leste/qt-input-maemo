#include "keymapper.h"
#include <cstring>

#include "utils-xcb.h"

namespace QXcb {
  // modifier masks for alt, meta, super, hyper, and mode_switch - detected when the application starts
  // and/or keyboard layout changes
  uchar qt_alt_mask = 0;
  uchar qt_meta_mask = 0;
  uchar qt_super_mask = 0;
  uchar qt_hyper_mask = 0;
  uchar qt_mode_switch_mask = 0;
  QLocale keyboardInputLocale = QLocale(QLocale::English);
  Qt::LayoutDirection keyboardInputDirection = Qt::LeftToRight;

  void clearMappings() {
    QByteArray layoutName;
    QByteArray variantName;

    xcb_screen_t *screen = xcb_setup_roots_iterator(xcb_get_setup(CONNECTION)).data;
    xcb_window_t root = screen->root;

    xcb_intern_atom_cookie_t atomCookie =
        xcb_intern_atom(CONNECTION, 0, strlen("_XKB_RULES_NAMES"), "_XKB_RULES_NAMES");
    xcb_intern_atom_reply_t *atomReply = xcb_intern_atom_reply(CONNECTION, atomCookie, nullptr);
    if (!atomReply) {
      qWarning("Qt6: unable to get _XKB_RULES_NAMES atom");
      return;
    }
    xcb_atom_t xkbRulesAtom = atomReply->atom;
    free(atomReply);

    xcb_get_property_cookie_t propCookie =
        xcb_get_property(CONNECTION, 0, root, xkbRulesAtom, XCB_ATOM_STRING, 0, 1024);
    xcb_get_property_reply_t *propReply = xcb_get_property_reply(CONNECTION, propCookie, nullptr);

    if (propReply && xcb_get_property_value_length(propReply) > 2) {
      char *data = static_cast<char *>(xcb_get_property_value(propReply));
      int nitems = xcb_get_property_value_length(propReply);

      char *names[5] = {nullptr, nullptr, nullptr, nullptr, nullptr};
      int nameLengths[5] = {0, 0, 0, 0, 0};

      char *p = data;
      char *end = data + nitems;
      int i = 0;
      while (p < end && i < 5) {
        names[i] = p;
        // compute length safely
        char *next = static_cast<char *>(memchr(p, '\0', end - p));
        if (!next) break; // no null terminator found
        nameLengths[i] = next - p;
        p = next + 1;
        i++;
      }

      xcb_xkb_get_state_cookie_t stateCookie = xcb_xkb_get_state(CONNECTION, XCB_XKB_CORE_DEVICE_ID);
      xcb_xkb_get_state_reply_t *stateReply = xcb_xkb_get_state_reply(CONNECTION, stateCookie, nullptr);
      uint8_t currentGroup = stateReply ? stateReply->group : 0;
      if (stateReply)
        free(stateReply);

      // the layout names and variants are saved in the _XKB_RULES_NAMES property as a comma separated list

      QByteArray layoutData(names[2], nameLengths[2]);
      QList<QByteArray> layoutNames = layoutData.split(',');
      if (uint(currentGroup) < uint(layoutNames.count()))
        layoutName = layoutNames.at(currentGroup); // copied safely

      QByteArray variantData(names[3], nameLengths[3]);
      QList<QByteArray> variantNames = variantData.split(',');
      if (uint(currentGroup) < uint(variantNames.count()))
        variantName = variantNames.at(currentGroup);
    }

    if (propReply)
      free(propReply);

    keyboardInputLocale = q_getKeyboardLocale(layoutName, variantName);
    keyboardInputDirection = keyboardInputLocale.textDirection();

    qDebug() << "keyboard input locale ="
             << keyboardInputLocale.name()
             << "direction ="
             << keyboardInputDirection;

    // reset modifier masks
    qt_alt_mask = 0;
    qt_meta_mask = 0;
    qt_super_mask = 0;
    qt_hyper_mask = 0;
    qt_mode_switch_mask = 0;

    xcb_xkb_get_map_cookie_t mapCookie =
        xcb_xkb_get_map(CONNECTION,
                        XCB_XKB_ID_USE_CORE_KBD, // deviceSpec = 0
                        XCB_XKB_MAP_PART_SAFE,    // full
                        0,                        // partial
                        0, 0,                     // firstType, nTypes
                        0, 0,                     // firstKeySym, nKeySyms (0=all)
                        0, 0,                     // firstKeyAction, nKeyActions
                        0, 0,                     // firstKeyBehavior, nKeyBehaviors
                        0,                         // virtualMods
                        0, 0,                     // firstKeyExplicit, nKeyExplicit
                        0, 0,                     // firstModMapKey, nModMapKeys
                        0, 0                      // firstVModMapKey, nVModMapKeys
        );

    xcb_xkb_get_map_reply_t *mapReply = xcb_xkb_get_map_reply(CONNECTION, mapCookie, nullptr);
    if (mapReply) {
      const int nKeys = mapReply->maxKeyCode - mapReply->minKeyCode + 1;
      const int keysymsPerKey = mapReply->nKeySyms;
      const int nModMapKeys = mapReply->nModMapKeys;

      // The reply is a 4-byte aligned buffer immediately after the struct
      uint8_t *ptr = reinterpret_cast<uint8_t*>(mapReply) + sizeof(xcb_xkb_get_map_reply_t);
      size_t remaining = mapReply->length * 4; // length in 4-byte units

      // KeySyms array
      xcb_keysym_t *keySyms = nullptr;
      if (keysymsPerKey > 0 && remaining >= nKeys * keysymsPerKey * sizeof(xcb_keysym_t)) {
        keySyms = reinterpret_cast<xcb_keysym_t*>(ptr);
        ptr += nKeys * keysymsPerKey * sizeof(xcb_keysym_t);
        remaining -= nKeys * keysymsPerKey * sizeof(xcb_keysym_t);
      }

      // Modifier map array
      uint8_t *modifierMap = nullptr;
      if (nModMapKeys > 0 && remaining >= nModMapKeys * 8) {
        modifierMap = ptr;
        ptr += nModMapKeys * 8;
        remaining -= nModMapKeys * 8;
      }

      const int firstModMapKey = mapReply->firstModMapKey;

      // Iterate all keycodes
      for (int keycode = mapReply->minKeyCode; keycode <= mapReply->maxKeyCode; ++keycode) {
        uint8_t mask = 0;

        // Modifier mask
        if (modifierMap && keycode >= firstModMapKey && keycode < firstModMapKey + nModMapKeys) {
          int base = (keycode - firstModMapKey) * 8;
          for (int mod = 0; mod < 8; ++mod) {
            if (base + mod < nModMapKeys * 8 && modifierMap[base + mod])
              mask |= (1 << mod);
          }
        }

        // KeySyms per key
        if (keySyms && keysymsPerKey > 0) {
          for (int g = 0; g < keysymsPerKey; ++g) {
            int ksIndex = (keycode - mapReply->minKeyCode) * keysymsPerKey + g;
            xcb_keysym_t keysym = keySyms[ksIndex];
            if (keysym != XCB_NO_SYMBOL)
              SETMASK(keysym, mask);
          }
        }
      }

      free(mapReply);
    }

    // Set default masks if needed
    if (qt_alt_mask == 0)
      qt_alt_mask = Mod1Mask;
    if (qt_meta_mask == 0)
      qt_meta_mask = Mod4Mask;
    if (qt_meta_mask == 0 || qt_meta_mask == qt_alt_mask) {
      qt_meta_mask = qt_super_mask;
      if (qt_meta_mask == 0 || qt_meta_mask == qt_alt_mask)
        qt_meta_mask = qt_hyper_mask;
    }

    qDebug() << "qt_alt_mask =" << qt_alt_mask;
    qDebug() << "qt_meta_mask =" << qt_meta_mask;
    qDebug() << "qt_super_mask =" << qt_super_mask;
    qDebug() << "qt_hyper_mask =" << qt_hyper_mask;
    qDebug() << "qt_mode_switch_mask =" << qt_mode_switch_mask;
    qDebug() << "qt_num_lock_mask =" << qt_num_lock_mask;
  }

  const unsigned short katakanaKeysymsToUnicode[] = {
      0x0000, 0x3002, 0x300C, 0x300D, 0x3001, 0x30FB, 0x30F2, 0x30A1, 0x30A3, 0x30A5, 0x30A7, 0x30A9, 0x30E3,
      0x30E5, 0x30E7, 0x30C3, 0x30FC, 0x30A2, 0x30A4, 0x30A6, 0x30A8, 0x30AA, 0x30AB, 0x30AD, 0x30AF, 0x30B1,
      0x30B3, 0x30B5, 0x30B7, 0x30B9, 0x30BB, 0x30BD, 0x30BF, 0x30C1, 0x30C4, 0x30C6, 0x30C8, 0x30CA, 0x30CB,
      0x30CC, 0x30CD, 0x30CE, 0x30CF, 0x30D2, 0x30D5, 0x30D8, 0x30DB, 0x30DE, 0x30DF, 0x30E0, 0x30E1, 0x30E2,
      0x30E4, 0x30E6, 0x30E8, 0x30E9, 0x30EA, 0x30EB, 0x30EC, 0x30ED, 0x30EF, 0x30F3, 0x309B, 0x309C};

  const unsigned short cyrillicKeysymsToUnicode[] = {
      0x0000, 0x0452, 0x0453, 0x0451, 0x0454, 0x0455, 0x0456, 0x0457, 0x0458, 0x0459, 0x045a, 0x045b, 0x045c, 0x0000,
      0x045e, 0x045f, 0x2116, 0x0402, 0x0403, 0x0401, 0x0404, 0x0405, 0x0406, 0x0407, 0x0408, 0x0409, 0x040a, 0x040b,
      0x040c, 0x0000, 0x040e, 0x040f, 0x044e, 0x0430, 0x0431, 0x0446, 0x0434, 0x0435, 0x0444, 0x0433, 0x0445, 0x0438,
      0x0439, 0x043a, 0x043b, 0x043c, 0x043d, 0x043e, 0x043f, 0x044f, 0x0440, 0x0441, 0x0442, 0x0443, 0x0436, 0x0432,
      0x044c, 0x044b, 0x0437, 0x0448, 0x044d, 0x0449, 0x0447, 0x044a, 0x042e, 0x0410, 0x0411, 0x0426, 0x0414, 0x0415,
      0x0424, 0x0413, 0x0425, 0x0418, 0x0419, 0x041a, 0x041b, 0x041c, 0x041d, 0x041e, 0x041f, 0x042f, 0x0420, 0x0421,
      0x0422, 0x0423, 0x0416, 0x0412, 0x042c, 0x042b, 0x0417, 0x0428, 0x042d, 0x0429, 0x0427, 0x042a};

  const unsigned short greekKeysymsToUnicode[] = {
      0x0000, 0x0386, 0x0388, 0x0389, 0x038a, 0x03aa, 0x0000, 0x038c, 0x038e, 0x03ab, 0x0000, 0x038f, 0x0000, 0x0000,
      0x0385, 0x2015, 0x0000, 0x03ac, 0x03ad, 0x03ae, 0x03af, 0x03ca, 0x0390, 0x03cc, 0x03cd, 0x03cb, 0x03b0, 0x03ce,
      0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0391, 0x0392, 0x0393, 0x0394, 0x0395, 0x0396, 0x0397, 0x0398, 0x0399,
      0x039a, 0x039b, 0x039c, 0x039d, 0x039e, 0x039f, 0x03a0, 0x03a1, 0x03a3, 0x0000, 0x03a4, 0x03a5, 0x03a6, 0x03a7,
      0x03a8, 0x03a9, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x03b1, 0x03b2, 0x03b3, 0x03b4, 0x03b5,
      0x03b6, 0x03b7, 0x03b8, 0x03b9, 0x03ba, 0x03bb, 0x03bc, 0x03bd, 0x03be, 0x03bf, 0x03c0, 0x03c1, 0x03c3, 0x03c2,
      0x03c4, 0x03c5, 0x03c6, 0x03c7, 0x03c8, 0x03c9, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000};

  const unsigned short technicalKeysymsToUnicode[] = {
      0x0000, 0x23B7, 0x250C, 0x2500, 0x2320, 0x2321, 0x2502, 0x23A1, 0x23A3, 0x23A4, 0x23A6, 0x239B, 0x239D, 0x239E,
      0x23A0, 0x23A8, 0x23AC, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000,
      0x2264, 0x2260, 0x2265, 0x222B, 0x2234, 0x221D, 0x221E, 0x0000, 0x0000, 0x2207, 0x0000, 0x0000, 0x223C, 0x2243,
      0x0000, 0x0000, 0x0000, 0x21D4, 0x21D2, 0x2261, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x221A, 0x0000,
      0x0000, 0x0000, 0x2282, 0x2283, 0x2229, 0x222A, 0x2227, 0x2228, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000,
      0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x2202, 0x0000, 0x0000, 0x0000, 0x0000,
      0x0000, 0x0000, 0x0192, 0x0000, 0x0000, 0x0000, 0x0000, 0x2190, 0x2191, 0x2192, 0x2193, 0x0000};

  const unsigned short specialKeysymsToUnicode[] = {0x25C6, 0x2592, 0x2409, 0x240C, 0x240D, 0x240A, 0x0000, 0x0000,
                                                    0x2424, 0x240B, 0x2518, 0x2510, 0x250C, 0x2514, 0x253C, 0x23BA,
                                                    0x23BB, 0x2500, 0x23BC, 0x23BD, 0x251C, 0x2524, 0x2534, 0x252C,
                                                    0x2502, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000};

  const unsigned short publishingKeysymsToUnicode[] = {
      0x0000, 0x2003, 0x2002, 0x2004, 0x2005, 0x2007, 0x2008, 0x2009, 0x200a, 0x2014, 0x2013, 0x0000, 0x0000, 0x0000,
      0x2026, 0x2025, 0x2153, 0x2154, 0x2155, 0x2156, 0x2157, 0x2158, 0x2159, 0x215a, 0x2105, 0x0000, 0x0000, 0x2012,
      0x2329, 0x0000, 0x232a, 0x0000, 0x0000, 0x0000, 0x0000, 0x215b, 0x215c, 0x215d, 0x215e, 0x0000, 0x0000, 0x2122,
      0x2613, 0x0000, 0x25c1, 0x25b7, 0x25cb, 0x25af, 0x2018, 0x2019, 0x201c, 0x201d, 0x211e, 0x0000, 0x2032, 0x2033,
      0x0000, 0x271d, 0x0000, 0x25ac, 0x25c0, 0x25b6, 0x25cf, 0x25ae, 0x25e6, 0x25ab, 0x25ad, 0x25b3, 0x25bd, 0x2606,
      0x2022, 0x25aa, 0x25b2, 0x25bc, 0x261c, 0x261e, 0x2663, 0x2666, 0x2665, 0x0000, 0x2720, 0x2020, 0x2021, 0x2713,
      0x2717, 0x266f, 0x266d, 0x2642, 0x2640, 0x260e, 0x2315, 0x2117, 0x2038, 0x201a, 0x201e, 0x0000};

  const unsigned short aplKeysymsToUnicode[] = {
      0x0000, 0x0000, 0x0000, 0x003c, 0x0000, 0x0000, 0x003e, 0x0000, 0x2228, 0x2227, 0x0000, 0x0000, 0x0000, 0x0000,
      0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000,
      0x0000, 0x0000, 0x0000, 0x0000, 0x00af, 0x0000, 0x22a5, 0x2229, 0x230a, 0x0000, 0x005f, 0x0000, 0x0000, 0x0000,
      0x2218, 0x0000, 0x2395, 0x0000, 0x22a4, 0x25cb, 0x0000, 0x0000, 0x0000, 0x2308, 0x0000, 0x0000, 0x222a, 0x0000,
      0x2283, 0x0000, 0x2282, 0x0000, 0x22a2, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000,
      0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000,
      0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x22a3, 0x0000, 0x0000, 0x0000};

  const unsigned short koreanKeysymsToUnicode[] = {
      0x0000, 0x3131, 0x3132, 0x3133, 0x3134, 0x3135, 0x3136, 0x3137, 0x3138, 0x3139, 0x313a, 0x313b, 0x313c, 0x313d,
      0x313e, 0x313f, 0x3140, 0x3141, 0x3142, 0x3143, 0x3144, 0x3145, 0x3146, 0x3147, 0x3148, 0x3149, 0x314a, 0x314b,
      0x314c, 0x314d, 0x314e, 0x314f, 0x3150, 0x3151, 0x3152, 0x3153, 0x3154, 0x3155, 0x3156, 0x3157, 0x3158, 0x3159,
      0x315a, 0x315b, 0x315c, 0x315d, 0x315e, 0x315f, 0x3160, 0x3161, 0x3162, 0x3163, 0x11a8, 0x11a9, 0x11aa, 0x11ab,
      0x11ac, 0x11ad, 0x11ae, 0x11af, 0x11b0, 0x11b1, 0x11b2, 0x11b3, 0x11b4, 0x11b5, 0x11b6, 0x11b7, 0x11b8, 0x11b9,
      0x11ba, 0x11bb, 0x11bc, 0x11bd, 0x11be, 0x11bf, 0x11c0, 0x11c1, 0x11c2, 0x316d, 0x3171, 0x3178, 0x317f, 0x3181,
      0x3184, 0x3186, 0x318d, 0x318e, 0x11eb, 0x11f0, 0x11f9, 0x0000, 0x0000, 0x0000, 0x0000, 0x20a9};

  KeysymEntry keysym_table[] = {
      {0x0000, ".notdef"},
      {0x0020, "space"},
      {0x0021, "exclam"},
      {0x0022, "quotedbl"},
      {0x0023, "numbersign"},
      {0x0024, "dollar"},
      {0x0025, "percent"},
      {0x0026, "ampersand"},
      {0x0027, "quotesingle"},
      {0x0028, "parenleft"},
      {0x0029, "parenright"},
      {0x002A, "asterisk"},
      {0x002B, "plus"},
      {0x002C, "comma"},
      {0x002D, "hyphen"},
      {0x002E, "period"},
      {0x002F, "slash"},
      {0x0030, "zero"},
      {0x0031, "one"},
      {0x0032, "two"},
      {0x0033, "three"},
      {0x0034, "four"},
      {0x0035, "five"},
      {0x0036, "six"},
      {0x0037, "seven"},
      {0x0038, "eight"},
      {0x0039, "nine"},
      {0x003A, "colon"},
      {0x003B, "semicolon"},
      {0x003C, "less"},
      {0x003D, "equal"},
      {0x003E, "greater"},
      {0x003F, "question"},
      {0x0040, "at"},
      {0x0041, "A"},
      {0x0042, "B"},
      {0x0043, "C"},
      {0x0044, "D"},
      {0x0045, "E"},
      {0x0046, "F"},
      {0x0047, "G"},
      {0x0048, "H"},
      {0x0049, "I"},
      {0x004A, "J"},
      {0x004B, "K"},
      {0x004C, "L"},
      {0x004D, "M"},
      {0x004E, "N"},
      {0x004F, "O"},
      {0x0050, "P"},
      {0x0051, "Q"},
      {0x0052, "R"},
      {0x0053, "S"},
      {0x0054, "T"},
      {0x0055, "U"},
      {0x0056, "V"},
      {0x0057, "W"},
      {0x0058, "X"},
      {0x0059, "Y"},
      {0x005A, "Z"},
      {0x005B, "bracketleft"},
      {0x005C, "backslash"},
      {0x005D, "bracketright"},
      {0x005E, "asciicircum"},
      {0x005F, "underscore"},
      {0x0060, "grave"},
      {0x0061, "a"},
      {0x0062, "b"},
      {0x0063, "c"},
      {0x0064, "d"},
      {0x0065, "e"},
      {0x0066, "f"},
      {0x0067, "g"},
      {0x0068, "h"},
      {0x0069, "i"},
      {0x006A, "j"},
      {0x006B, "k"},
      {0x006C, "l"},
      {0x006D, "m"},
      {0x006E, "n"},
      {0x006F, "o"},
      {0x0070, "p"},
      {0x0071, "q"},
      {0x0072, "r"},
      {0x0073, "s"},
      {0x0074, "t"},
      {0x0075, "u"},
      {0x0076, "v"},
      {0x0077, "w"},
      {0x0078, "x"},
      {0x0079, "y"},
      {0x007A, "z"},
      {0x007B, "braceleft"},
      {0x007C, "bar"},
      {0x007D, "braceright"},
      {0x007E, "asciitilde"},
      {0x00A0, "space"},
      {0x00A1, "exclamdown"},
      {0x00A2, "cent"},
      {0x00A3, "sterling"},
      {0x00A4, "currency"},
      {0x00A5, "yen"},
      {0x00A6, "brokenbar"},
      {0x00A7, "section"},
      {0x00A8, "dieresis"},
      {0x00A9, "copyright"},
      {0x00AA, "ordfeminine"},
      {0x00AB, "guillemotleft"},
      {0x00AC, "logicalnot"},
      {0x00AD, "hyphen"},
      {0x00AE, "registered"},
      {0x00AF, "macron"},
      {0x00B0, "degree"},
      {0x00B1, "plusminus"},
      {0x00B2, "twosuperior"},
      {0x00B3, "threesuperior"},
      {0x00B4, "acute"},
      {0x00B5, "mu"},
      {0x00B6, "paragraph"},
      {0x00B7, "periodcentered"},
      {0x00B8, "cedilla"},
      {0x00B9, "onesuperior"},
      {0x00BA, "ordmasculine"},
      {0x00BB, "guillemotright"},
      {0x00BC, "onequarter"},
      {0x00BD, "onehalf"},
      {0x00BE, "threequarters"},
      {0x00BF, "questiondown"},
      {0x00C0, "Agrave"},
      {0x00C1, "Aacute"},
      {0x00C2, "Acircumflex"},
      {0x00C3, "Atilde"},
      {0x00C4, "Adieresis"},
      {0x00C5, "Aring"},
      {0x00C6, "AE"},
      {0x00C7, "Ccedilla"},
      {0x00C8, "Egrave"},
      {0x00C9, "Eacute"},
      {0x00CA, "Ecircumflex"},
      {0x00CB, "Edieresis"},
      {0x00CC, "Igrave"},
      {0x00CD, "Iacute"},
      {0x00CE, "Icircumflex"},
      {0x00CF, "Idieresis"},
      {0x00D0, "Eth"},
      {0x00D1, "Ntilde"},
      {0x00D2, "Ograve"},
      {0x00D3, "Oacute"},
      {0x00D4, "Ocircumflex"},
      {0x00D5, "Otilde"},
      {0x00D6, "Odieresis"},
      {0x00D7, "multiply"},
      {0x00D8, "Oslash"},
      {0x00D9, "Ugrave"},
      {0x00DA, "Uacute"},
      {0x00DB, "Ucircumflex"},
      {0x00DC, "Udieresis"},
      {0x00DD, "Yacute"},
      {0x00DE, "Thorn"},
      {0x00DF, "germandbls"},
      {0x00E0, "agrave"},
      {0x00E1, "aacute"},
      {0x00E2, "acircumflex"},
      {0x00E3, "atilde"},
      {0x00E4, "adieresis"},
      {0x00E5, "aring"},
      {0x00E6, "ae"},
      {0x00E7, "ccedilla"},
      {0x00E8, "egrave"},
      {0x00E9, "eacute"},
      {0x00EA, "ecircumflex"},
      {0x00EB, "edieresis"},
      {0x00EC, "igrave"},
      {0x00ED, "iacute"},
      {0x00EE, "icircumflex"},
      {0x00EF, "idieresis"},
      {0x00F0, "eth"},
      {0x00F1, "ntilde"},
      {0x00F2, "ograve"},
      {0x00F3, "oacute"},
      {0x00F4, "ocircumflex"},
      {0x00F5, "otilde"},
      {0x00F6, "odieresis"},
      {0x00F7, "divide"},
      {0x00F8, "oslash"},
      {0x00F9, "ugrave"},
      {0x00FA, "uacute"},
      {0x00FB, "ucircumflex"},
      {0x00FC, "udieresis"},
      {0x00FD, "yacute"},
      {0x00FE, "thorn"},
      {0x00FF, "ydieresis"},
      {0x0100, "Amacron"},
      {0x0101, "amacron"},
      {0x0102, "Abreve"},
      {0x0103, "abreve"},
      {0x0104, "Aogonek"},
      {0x0105, "aogonek"},
      {0x0106, "Cacute"},
      {0x0107, "cacute"},
      {0x0108, "Ccircumflex"},
      {0x0109, "ccircumflex"},
      {0x010A, "Cdotaccent"},
      {0x010B, "cdotaccent"},
      {0x010C, "Ccaron"},
      {0x010D, "ccaron"},
      {0x010E, "Dcaron"},
      {0x010F, "dcaron"},
      {0x0110, "Dcroat"},
      {0x0111, "dcroat"},
      {0x0112, "Emacron"},
      {0x0113, "emacron"},
      {0x0114, "Ebreve"},
      {0x0115, "ebreve"},
      {0x0116, "Edotaccent"},
      {0x0117, "edotaccent"},
      {0x0118, "Eogonek"},
      {0x0119, "eogonek"},
      {0x011A, "Ecaron"},
      {0x011B, "ecaron"},
      {0x011C, "Gcircumflex"},
      {0x011D, "gcircumflex"},
      {0x011E, "Gbreve"},
      {0x011F, "gbreve"},
      {0x0120, "Gdotaccent"},
      {0x0121, "gdotaccent"},
      {0x0122, "Gcommaaccent"},
      {0x0123, "gcommaaccent"},
      {0x0124, "Hcircumflex"},
      {0x0125, "hcircumflex"},
      {0x0126, "Hbar"},
      {0x0127, "hbar"},
      {0x0128, "Itilde"},
      {0x0129, "itilde"},
      {0x012A, "Imacron"},
      {0x012B, "imacron"},
      {0x012C, "Ibreve"},
      {0x012D, "ibreve"},
      {0x012E, "Iogonek"},
      {0x012F, "iogonek"},
      {0x0130, "Idotaccent"},
      {0x0131, "dotlessi"},
      {0x0132, "IJ"},
      {0x0133, "ij"},
      {0x0134, "Jcircumflex"},
      {0x0135, "jcircumflex"},
      {0x0136, "Kcommaaccent"},
      {0x0137, "kcommaaccent"},
      {0x0138, "kgreenlandic"},
      {0x0139, "Lacute"},
      {0x013A, "lacute"},
      {0x013B, "Lcommaaccent"},
      {0x013C, "lcommaaccent"},
      {0x013D, "Lcaron"},
      {0x013E, "lcaron"},
      {0x013F, "Ldot"},
      {0x0140, "ldot"},
      {0x0141, "Lslash"},
      {0x0142, "lslash"},
      {0x0143, "Nacute"},
      {0x0144, "nacute"},
      {0x0145, "Ncommaaccent"},
      {0x0146, "ncommaaccent"},
      {0x0147, "Ncaron"},
      {0x0148, "ncaron"},
      {0x0149, "napostrophe"},
      {0x014A, "Eng"},
      {0x014B, "eng"},
      {0x014C, "Omacron"},
      {0x014D, "omacron"},
      {0x014E, "Obreve"},
      {0x014F, "obreve"},
      {0x0150, "Ohungarumlaut"},
      {0x0151, "ohungarumlaut"},
      {0x0152, "OE"},
      {0x0153, "oe"},
      {0x0154, "Racute"},
      {0x0155, "racute"},
      {0x0156, "Rcommaaccent"},
      {0x0157, "rcommaaccent"},
      {0x0158, "Rcaron"},
      {0x0159, "rcaron"},
      {0x015A, "Sacute"},
      {0x015B, "sacute"},
      {0x015C, "Scircumflex"},
      {0x015D, "scircumflex"},
      {0x015E, "Scedilla"},
      {0x015F, "scedilla"},
      {0x0160, "Scaron"},
      {0x0161, "scaron"},
      {0x0164, "Tcaron"},
      {0x0165, "tcaron"},
      {0x0166, "Tbar"},
      {0x0167, "tbar"},
      {0x0168, "Utilde"},
      {0x0169, "utilde"},
      {0x016A, "Umacron"},
      {0x016B, "umacron"},
      {0x016C, "Ubreve"},
      {0x016D, "ubreve"},
      {0x016E, "Uring"},
      {0x016F, "uring"},
      {0x0170, "Uhungarumlaut"},
      {0x0171, "uhungarumlaut"},
      {0x0172, "Uogonek"},
      {0x0173, "uogonek"},
      {0x0174, "Wcircumflex"},
      {0x0175, "wcircumflex"},
      {0x0176, "Ycircumflex"},
      {0x0177, "ycircumflex"},
      {0x0178, "Ydieresis"},
      {0x0179, "Zacute"},
      {0x017A, "zacute"},
      {0x017B, "Zdotaccent"},
      {0x017C, "zdotaccent"},
      {0x017D, "Zcaron"},
      {0x017E, "zcaron"},
      {0x017F, "longs"},
      {0x0192, "florin"},
      {0x01A0, "Ohorn"},
      {0x01A1, "ohorn"},
      {0x01AF, "Uhorn"},
      {0x01B0, "uhorn"},
      {0x01E6, "Gcaron"},
      {0x01E7, "gcaron"},
      {0x01FA, "Aringacute"},
      {0x01FB, "aringacute"},
      {0x01FC, "AEacute"},
      {0x01FD, "aeacute"},
      {0x01FE, "Oslashacute"},
      {0x01FF, "oslashacute"},
      {0x0218, "Scommaaccent"},
      {0x0219, "scommaaccent"},
      {0x021A, "Tcommaaccent"},
      {0x021B, "tcommaaccent"},
      {0x02BC, "afii57929"},
      {0x02BD, "afii64937"},
      {0x02C6, "circumflex"},
      {0x02C7, "caron"},
      {0x02D8, "breve"},
      {0x02D9, "dotaccent"},
      {0x02DA, "ring"},
      {0x02DB, "ogonek"},
      {0x02DC, "tilde"},
      {0x02DD, "hungarumlaut"},
      {0x0300, "gravecomb"},
      {0x0301, "acutecomb"},
      {0x0303, "tildecomb"},
      {0x0309, "hookabovecomb"},
      {0x0323, "dotbelowcomb"},
      {0x0384, "tonos"},
      {0x0385, "dieresistonos"},
      {0x0386, "Alphatonos"},
      {0x0387, "anoteleia"},
      {0x0388, "Epsilontonos"},
      {0x0389, "Etatonos"},
      {0x038A, "Iotatonos"},
      {0x038C, "Omicrontonos"},
      {0x038E, "Upsilontonos"},
      {0x038F, "Omegatonos"},
      {0x0390, "iotadieresistonos"},
      {0x0391, "Alpha"},
      {0x0392, "Beta"},
      {0x0393, "Gamma"},
      {0x0394, "Delta"},
      {0x0395, "Epsilon"},
      {0x0396, "Zeta"},
      {0x0397, "Eta"},
      {0x0398, "Theta"},
      {0x0399, "Iota"},
      {0x039A, "Kappa"},
      {0x039B, "Lambda"},
      {0x039C, "Mu"},
      {0x039D, "Nu"},
      {0x039E, "Xi"},
      {0x039F, "Omicron"},
      {0x03A0, "Pi"},
      {0x03A1, "Rho"},
      {0x03A3, "Sigma"},
      {0x03A4, "Tau"},
      {0x03A5, "Upsilon"},
      {0x03A6, "Phi"},
      {0x03A7, "Chi"},
      {0x03A8, "Psi"},
      {0x03A9, "Omega"},
      {0x03AA, "Iotadieresis"},
      {0x03AB, "Upsilondieresis"},
      {0x03AC, "alphatonos"},
      {0x03AD, "epsilontonos"},
      {0x03AE, "etatonos"},
      {0x03AF, "iotatonos"},
      {0x03B0, "upsilondieresistonos"},
      {0x03B1, "alpha"},
      {0x03B2, "beta"},
      {0x03B3, "gamma"},
      {0x03B4, "delta"},
      {0x03B5, "epsilon"},
      {0x03B6, "zeta"},
      {0x03B7, "eta"},
      {0x03B8, "theta"},
      {0x03B9, "iota"},
      {0x03BA, "kappa"},
      {0x03BB, "lambda"},
      {0x03BC, "mu"},
      {0x03BD, "nu"},
      {0x03BE, "xi"},
      {0x03BF, "omicron"},
      {0x03C0, "pi"},
      {0x03C1, "rho"},
      {0x03C2, "sigma1"},
      {0x03C3, "sigma"},
      {0x03C4, "tau"},
      {0x03C5, "upsilon"},
      {0x03C6, "phi"},
      {0x03C7, "chi"},
      {0x03C8, "psi"},
      {0x03C9, "omega"},
      {0x03CA, "iotadieresis"},
      {0x03CB, "upsilondieresis"},
      {0x03CC, "omicrontonos"},
      {0x03CD, "upsilontonos"},
      {0x03CE, "omegatonos"},
      {0x03D1, "theta1"},
      {0x03D2, "Upsilon1"},
      {0x03D5, "phi1"},
      {0x03D6, "omega1"},
  };

  Qt::KeyboardModifiers translateModifiers(int s) {
    Qt::KeyboardModifiers ret{0};
    if (s & ShiftMask)
      ret |= Qt::ShiftModifier;
    if (s & ControlMask)
      ret |= Qt::ControlModifier;
    if (s & qt_alt_mask)
      ret |= Qt::AltModifier;
    if (s & qt_meta_mask)
      ret |= Qt::MetaModifier;
    if (s & qt_mode_switch_mask)
      ret |= Qt::GroupSwitchModifier;
    return ret;
  }

  QLocale q_getKeyboardLocale(const QByteArray &layoutName, const QByteArray &variantName) {
    int i = 0;
    while (xkbLayoutData[i].layout != 0) {
      if (layoutName == xkbLayoutData[i].layout && variantName == xkbLayoutData[i].variant)
        return QLocale(xkbLayoutData[i].language, xkbLayoutData[i].country);
      ++i;
    }
    return QLocale::c();
  }
} // namespace QXcb
