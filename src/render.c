#include <stdio.h>
#include <string.h>

#include "highlight.h"
#include "keys.h"
#include "render.h"
#include "width.h"

static const char *const sgr[] = {
    [ST_PLAIN] = "0",      [ST_CMD] = "0;1",    [ST_KEYWORD] = "0;1;34",
    [ST_STRING] = "0;36",  [ST_VAR] = "0;94",   [ST_OP] = "0;34",
    [ST_COMMENT] = "0;90", [ST_ERROR] = "0;31",
};

struct pos {
	int row, col, width;
};

static size_t esc_len(const char *s) {
	size_t i = 1;
	if (s[i] == '[') {
		i++;
		while (s[i] && !(s[i] >= 0x40 && s[i] <= 0x7e))
			i++;
		return s[i] ? i + 1 : i;
	}
	if (s[i] == ']') {
		for (i++; s[i]; i++) {
			if (s[i] == '\a')
				return i + 1;
			if (s[i] == 0x1b && s[i + 1] == '\\')
				return i + 2;
		}
		return i;
	}
	return s[i] ? 2 : 1;
}

static int cp_width(uint32_t cp) {
	if (cp < 0x20 || cp == 0x7f)
		return 2;
	return width_of(cp);
}

int text_width(const char *s) {
	int w = 0;
	size_t n = strlen(s);
	for (size_t i = 0; i < n;) {
		if (s[i] == 0x1b) {
			i += esc_len(s + i);
			continue;
		}
		uint32_t cp;
		size_t len = utf8_decode(s + i, n - i, &cp);
		i += len ? len : 1;
		w += cp < 0x20 ? 0 : width_of(cp);
	}
	return w;
}

static void advance(struct pos *p, int w) {
	if (p->col + w > p->width) {
		p->row++;
		p->col = 0;
	}
	p->col += w;
}

static void walk(struct pos *p, const char *s) {
	size_t n = strlen(s);
	for (size_t i = 0; i < n;) {
		if (s[i] == 0x1b) {
			i += esc_len(s + i);
			continue;
		}
		uint32_t cp;
		size_t len = utf8_decode(s + i, n - i, &cp);
		i += len ? len : 1;
		if (cp >= 0x20)
			advance(p, width_of(cp));
	}
}

static void putf(struct obuf *o, const char *fmt, int v) {
	char buf[32];
	snprintf(buf, sizeof buf, fmt, v);
	ob_adds(o, buf);
}

void render(struct obuf *out, const struct render_in *in, int prev_row,
            struct render_out *ro) {
	struct pos p = {0, 0, in->width < 2 ? 2 : in->width};
	const char *s = in->text;
	ob_add(out, '\r');
	if (prev_row > 0)
		putf(out, "\x1b[%dA", prev_row);
	ob_adds(out, "\x1b[J");
	ob_adds(out, in->prompt);
	walk(&p, in->prompt);
	int style = -1, sel = -1, cr = 0, cc = 0;
	for (size_t i = 0;;) {
		uint32_t cp = 0;
		size_t len = 0;
		if (i < in->len) {
			len = utf8_decode(s + i, in->len - i, &cp);
			if (len == 0) {
				cp = 0xFFFD;
				len = 1;
			}
		}
		if (i == in->cur) {
			int w = i < in->len && cp != '\n' ? cp_width(cp) : 0;
			if (w && p.col + w > p.width) {
				cr = p.row + 1;
				cc = 0;
			} else if (p.col >= p.width) {
				cr = i == in->len ? p.row + 1 : p.row;
				cc = i == in->len ? 0 : p.width - 1;
			} else {
				cr = p.row;
				cc = p.col;
			}
		}
		if (i >= in->len)
			break;
		if (cp == '\n') {
			ob_adds(out, "\x1b[0m\r\n");
			style = sel = -1;
			ob_adds(out, in->cont);
			p.row++;
			p.col = 0;
			walk(&p, in->cont);
			i += len;
			continue;
		}
		int st = in->st ? in->st[i] : ST_PLAIN;
		int sl = i >= in->sel_a && i < in->sel_b;
		if (st != style || sl != sel) {
			ob_adds(out, "\x1b[");
			ob_adds(out, sgr[st < ST_ERROR + 1 ? st : 0]);
			ob_adds(out, sl ? ";7m" : "m");
			style = st;
			sel = sl;
		}
		if (cp == '\t') {
			int w = 8 - p.col % 8;
			for (int k = 0; k < w; k++) {
				advance(&p, 1);
				ob_add(out, ' ');
			}
		} else if (cp < 0x20 || cp == 0x7f) {
			char ctl[3] = {'^', (char)(cp ^ 0x40), 0};
			for (int k = 0; k < 2; k++) {
				advance(&p, 1);
				ob_add(out, ctl[k]);
			}
		} else {
			advance(&p, width_of(cp));
			ob_addn(out, s + i, len);
		}
		i += len;
	}
	ob_adds(out, "\x1b[0m");
	if (in->hint && *in->hint) {
		ob_adds(out, "\x1b[0;90m");
		const char *h = in->hint;
		size_t hn = strcspn(h, "\n");
		for (size_t i = 0; i < hn;) {
			uint32_t cp;
			size_t len = utf8_decode(h + i, hn - i, &cp);
			if (len == 0)
				break;
			if (cp >= 0x20 && cp != 0x7f) {
				advance(&p, width_of(cp));
				ob_addn(out, h + i, len);
			}
			i += len;
		}
		if (h[hn]) {
			advance(&p, 1);
			ob_add(out, ' ');
			advance(&p, 1);
			ob_adds(out, "\xe2\x80\xa6");
		}
		ob_adds(out, "\x1b[0m");
	}
	if (p.col >= p.width) {
		ob_adds(out, "\r\n");
		p.row++;
		p.col = 0;
	}
	for (size_t m = 0; m < in->nmenu; m++) {
		ob_adds(out, "\r\n");
		p.row++;
		p.col = 0;
		ob_adds(out, m == in->menu_sel ? "\x1b[0;7m" : "\x1b[0m");
		const char *t = in->menu[m];
		size_t tn = strlen(t);
		int used = 0;
		for (size_t i = 0; i < tn;) {
			uint32_t cp;
			size_t len = utf8_decode(t + i, tn - i, &cp);
			if (len == 0)
				break;
			const char *show = t + i;
			size_t sn = len;
			int w = cp >= 0x20 && cp != 0x7f ? width_of(cp) : 0;
			if (cp == '\n') {
				show = "\xe2\x86\xb5";
				sn = 3;
				w = 1;
			} else if (cp == '\t') {
				if (used + 2 > p.width - 1)
					break;
				ob_adds(out, m == in->menu_sel ? "  " : "  \x1b[0;90m");
				used += 2;
				i += len;
				continue;
			}
			if (used + w > p.width - 1)
				break;
			if (w || cp >= 0x20)
				ob_addn(out, show, sn);
			used += w;
			i += len;
		}
		p.col = used;
		ob_adds(out, "\x1b[0m");
	}
	ro->end_row = p.row;
	ro->end_col = p.col;
	if (p.row > cr)
		putf(out, "\x1b[%dA", p.row - cr);
	ob_add(out, '\r');
	if (cc > 0)
		putf(out, "\x1b[%dC", cc);
	ro->cur_row = cr;
	ro->cur_col = cc;
}
