#pragma once
#include <iostream>
#include <cstring>

#include <QDebug>
#include <QObject>
#include <QKeyEvent>
#include <QX11Info>
#include <QGuiApplication>
#include <QString>
#include <QByteArray>

// after Qt includes
#include <xcb/xcb.h>
#define explicit xcb_explicit
extern "C" {
#include <xcb/xkb.h>
}
#undef explicit
#include <xcb/xcb_keysyms.h>
extern "C" {
#include <X11/keysym.h>
#define XK_MISCELLANY
#define XK_LATIN1
#define XK_KOREAN
#define XK_XKB_KEYS
#include <X11/keysymdef.h>
#include <X11/XF86keysym.h>
#include <xkbcommon/xkbcommon.h>
}

#include "keymapper.h"
#include "utils-hildon.h"

namespace QXcb {
  extern xcb_connection_t* CONNECTION;
  inline xcb_client_message_event_t* createMessageEvent() {
    auto *event = static_cast<xcb_client_message_event_t *>(calloc(1, sizeof(xcb_client_message_event_t)));
    if (!event) {
      qWarning() << "could not allocate memory for xcb event";
      free(event);
      return nullptr;
    }
    return event;
  }
  inline QHildonIMAtom hildon_atom(const HildonIMAtom hildon_enum) {
    for (QMap<xcb_atom_t, QHildonIMAtom>::iterator it = HILDON_ATOM_MAP.begin(); it != HILDON_ATOM_MAP.end(); ++it)
      if (it.value().hildon_enum == hildon_enum) return it.value();
    qWarning() << "Could not resolve Hildon atom: " << hildon_enum;
    return {};
  }
  xcb_keysym_t keyCodeToKeySym(xcb_keycode_t keycode);
  void initialiseHildonAtoms();
  void initialiseHildonComEnums();
  xcb_window_t findHildonIm();
  xcb_keysym_t XKeycodeToKeysym(int keycode);  // xcb version of this Xlib function

  xcb_keysym_t getKeySymForLevel(xcb_keycode_t keycode, int level);
  QChar keysymToUnicode(unsigned char byte3, unsigned char byte4);
  QString maemo5TranslateKeySym(KeySym keysym);
  QString translateKeySym(xcb_keysym_t keysym,
                               uint xmodifiers,
                               int &code,
                               Qt::KeyboardModifiers &modifiers,
                               QByteArray &chars,
                               int &count);
  int translateKeySym(xcb_keysym_t keysym);

  //QString translateKeycodeAndState(KeyCode key, uint state, KeySym &keysym);
  QString translateKeycodeAndState(xcb_keycode_t key, uint state, xcb_keysym_t &keysym);
  // QString translateKeycodeAndState(xcb_keycode_t key, uint state, struct xkb_state *xkbState, xkb_keysym_t &keysym);

  inline void xcbConvertCase(KeySym keysym, KeySym &lower, KeySym &upper) {
    static xcb_key_symbols_t *keysyms = nullptr;

    if (!keysyms) {
      keysyms = xcb_key_symbols_alloc(CONNECTION);
      if (!keysyms) {
        lower = NoSymbol;
        upper = NoSymbol;
        return;
      }
    }

    xcb_keycode_t *keycodes = xcb_key_symbols_get_keycode(keysyms, keysym);
    if (!keycodes || !keycodes[0]) {
      lower = NoSymbol;
      upper = NoSymbol;
      if (keycodes) free(keycodes);
      return;
    }

    lower = xcb_key_symbols_get_keysym(keysyms, keycodes[0], 0);
    upper = xcb_key_symbols_get_keysym(keysyms, keycodes[0], 1);

    if (lower == XCB_NO_SYMBOL) lower = NoSymbol;
    if (upper == XCB_NO_SYMBOL) upper = NoSymbol;

    free(keycodes);
  }

  // XKeysymToString replacement
  const char *XKeysymToStringQt(KeySym keysym);
  KeySym XStringToKeysymQt(const char *name);
  QKeyEvent* wat(xcb_generic_event_t *gev);
}
