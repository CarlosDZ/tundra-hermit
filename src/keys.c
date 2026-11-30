#include <string.h>

#include "keys.h"

#define CSI_MAX 64

size_t utf8_decode(const char *s, size_t n, uint32_t *cp) {
	const unsigned char *p = (const unsigned char *)s;
	if (n == 0)
		return 0;
	unsigned c = p[0];
	size_t len = c < 0x80       ? 1
	             : c >> 5 == 6  ? 2
	             : c >> 4 == 14 ? 3
	             : c >> 3 == 30 ? 4
	                            : 0;
	if (len == 0) {
		*cp = 0xFFFD;
		return 1;
	}
	if (len > n)
		return 0;
	uint32_t v = len == 1   ? c
	             : len == 2 ? c & 0x1F
	             : len == 3 ? c & 0x0F
	                        : c & 7;
	for (size_t i = 1; i < len; i++) {
		if ((p[i] & 0xC0) != 0x80) {
			*cp = 0xFFFD;
			return i;
		}
		v = v << 6 | (p[i] & 0x3F);
	}
	if (v > 0x10FFFF || (v >= 0xD800 && v <= 0xDFFF))
		v = 0xFFFD;
	*cp = v;
	return len;
}

size_t utf8_encode(uint32_t cp, char *out) {
	if (cp < 0x80) {
		out[0] = (char)cp;
		return 1;
	}
	if (cp < 0x800) {
		out[0] = (char)(0xC0 | cp >> 6);
		out[1] = (char)(0x80 | (cp & 0x3F));
		return 2;
	}
	if (cp < 0x10000) {
		out[0] = (char)(0xE0 | cp >> 12);
		out[1] = (char)(0x80 | (cp >> 6 & 0x3F));
		out[2] = (char)(0x80 | (cp & 0x3F));
		return 3;
	}
	out[0] = (char)(0xF0 | cp >> 18);
	out[1] = (char)(0x80 | (cp >> 12 & 0x3F));
	out[2] = (char)(0x80 | (cp >> 6 & 0x3F));
	out[3] = (char)(0x80 | (cp & 0x3F));
	return 4;
}

static size_t plain(const char *buf, size_t n, int final, struct key *k) {
	unsigned char b = (unsigned char)buf[0];
	k->mods = 0;
	if (b == '\r') {
		k->code = KEY_ENTER;
	} else if (b == '\t') {
		k->code = KEY_TAB;
	} else if (b == 0x7f || b == 0x08) {
		k->code = KEY_BACKSPACE;
	} else if (b == 0) {
		k->code = ' ';
		k->mods = MOD_CTRL;
	} else if (b < 0x1b) {
		k->code = 'a' + b - 1;
		k->mods = MOD_CTRL;
	} else if (b < 0x20) {
		k->code = "\\]^_"[b - 0x1c];
		k->mods = MOD_CTRL;
	} else {
		uint32_t cp;
		size_t len = utf8_decode(buf, n, &cp);
		if (len == 0) {
			if (!final)
				return 0;
			cp = 0xFFFD;
			len = 1;
		}
		k->code = cp;
		return len;
	}
	return 1;
}

static uint32_t tilde_key(unsigned num) {
	switch (num) {
	case 1:
	case 7:
		return KEY_HOME;
	case 2:
		return KEY_INSERT;
	case 3:
		return KEY_DELETE;
	case 4:
	case 8:
		return KEY_END;
	case 5:
		return KEY_PGUP;
	case 6:
		return KEY_PGDN;
	}
	static const unsigned fn[] = {11, 12, 13, 14, 15, 17,
	                              18, 19, 20, 21, 23, 24};
	for (unsigned i = 0; i < 12; i++)
		if (fn[i] == num)
			return KEY_F1 + i;
	return KEY_UNKNOWN;
}

static uint32_t letter_key(char c) {
	switch (c) {
	case 'A':
		return KEY_UP;
	case 'B':
		return KEY_DOWN;
	case 'C':
		return KEY_RIGHT;
	case 'D':
		return KEY_LEFT;
	case 'H':
		return KEY_HOME;
	case 'F':
		return KEY_END;
	case 'P':
	case 'Q':
	case 'R':
	case 'S':
		return KEY_F1 + (uint32_t)(c - 'P');
	}
	return KEY_UNKNOWN;
}

static uint32_t u_key(unsigned num) {
	switch (num) {
	case 27:
		return KEY_ESC;
	case 13:
		return KEY_ENTER;
	case 9:
		return KEY_TAB;
	case 127:
		return KEY_BACKSPACE;
	}
	if (num >= 57344)
		return KEY_UNKNOWN;
	return num;
}

static const char paste_end[] = "\x1b[201~";

static size_t csi(const char *buf, size_t n, int final, struct key *k) {
	size_t i = 2;
	while (i < n && i < CSI_MAX) {
		unsigned char c = (unsigned char)buf[i];
		if (c >= 0x40 && c <= 0x7e)
			break;
		i++;
	}
	if (i >= n || i >= CSI_MAX) {
		if (!final && i < CSI_MAX)
			return 0;
		k->code = KEY_ESC;
		k->mods = 0;
		return 1;
	}
	char fin = buf[i];
	size_t end = i + 1;
	if (buf[2] == '?' || buf[2] == '>' || buf[2] == '<' || buf[2] == '=') {
		k->code = KEY_UNKNOWN;
		return end;
	}
	unsigned v[3][3] = {{0}};
	int have[3][3] = {{0}};
	int field = 0, sub = 0;
	for (size_t j = 2; j < i; j++) {
		char c = buf[j];
		if (c == ';') {
			field++;
			sub = 0;
		} else if (c == ':') {
			sub++;
		} else if (c >= '0' && c <= '9' && field < 3 && sub < 3 &&
		           v[field][sub] < 1000000) {
			v[field][sub] = v[field][sub] * 10 + (unsigned)(c - '0');
			have[field][sub] = 1;
		}
	}
	unsigned num = v[0][0];
	unsigned mods = have[1][0] ? v[1][0] : 1;
	unsigned type = have[1][1] ? v[1][1] : 1;
	k->mods = mods > 0 ? (mods - 1) & 15 : 0;
	if (fin == '~' && num == 200) {
		const char *start = buf + end;
		size_t left = n - end;
		const char *stop = NULL;
		for (size_t j = 0; j + sizeof paste_end - 1 <= left; j++) {
			if (memcmp(start + j, paste_end, sizeof paste_end - 1) == 0) {
				stop = start + j;
				break;
			}
		}
		if (!stop)
			return final ? end : 0;
		k->code = KEY_PASTE;
		k->mods = 0;
		k->text = start;
		k->len = (size_t)(stop - start);
		return end + k->len + sizeof paste_end - 1;
	}
	if (type == 3) {
		k->code = KEY_NONE;
		return end;
	}
	if (fin == 'u')
		k->code = u_key(num);
	else if (fin == '~')
		k->code = tilde_key(num);
	else if (fin == 'Z') {
		k->code = KEY_TAB;
		k->mods |= MOD_SHIFT;
	} else
		k->code = letter_key(fin);
	return end;
}

size_t key_decode(const char *buf, size_t n, int final, struct key *k) {
	memset(k, 0, sizeof *k);
	if (n == 0)
		return 0;
	if (buf[0] != 0x1b)
		return plain(buf, n, final, k);
	if (n == 1) {
		if (!final)
			return 0;
		k->code = KEY_ESC;
		return 1;
	}
	if (buf[1] == '[')
		return csi(buf, n, final, k);
	if (buf[1] == 'O') {
		if (n < 3) {
			if (!final)
				return 0;
			k->code = 'O';
			k->mods = MOD_ALT;
			return 2;
		}
		k->code = buf[2] == 'M' ? KEY_ENTER : letter_key(buf[2]);
		return 3;
	}
	if (buf[1] == 0x1b) {
		k->code = KEY_ESC;
		return 1;
	}
	size_t len = plain(buf + 1, n - 1, final, k);
	if (len == 0)
		return 0;
	k->mods |= MOD_ALT;
	return len + 1;
}
