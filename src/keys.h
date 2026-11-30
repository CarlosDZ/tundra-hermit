#ifndef HERMIT_KEYS_H
#define HERMIT_KEYS_H

#include <stddef.h>
#include <stdint.h>

enum {
	KEY_NONE = 0,
	KEY_ENTER = 0x110000,
	KEY_TAB,
	KEY_BACKSPACE,
	KEY_ESC,
	KEY_UP,
	KEY_DOWN,
	KEY_LEFT,
	KEY_RIGHT,
	KEY_HOME,
	KEY_END,
	KEY_INSERT,
	KEY_DELETE,
	KEY_PGUP,
	KEY_PGDN,
	KEY_F1,
	KEY_F12 = KEY_F1 + 11,
	KEY_PASTE,
	KEY_UNKNOWN,
};

enum { MOD_SHIFT = 1, MOD_ALT = 2, MOD_CTRL = 4, MOD_SUPER = 8 };

struct key {
	uint32_t code;
	unsigned mods;
	const char *text;
	size_t len;
};

size_t key_decode(const char *buf, size_t n, int final, struct key *k);
size_t utf8_decode(const char *s, size_t n, uint32_t *cp);
size_t utf8_encode(uint32_t cp, char *out);

#endif
