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

#define BOX_EDGE "\x1b[0;90m"
#define BOX_IN "\x1b[0;40m"
#define BOX_ON "\x1b[0;30;44m"
#define BOX_DESC "\x1b[37m"

static void pad(struct obuf *o, int n) {
	for (; n > 0; n--)
		ob_add(o, ' ');
}

static int part_width(const char *s, size_t n) {
	int w = 0;
	for (size_t i = 0; i < n;) {
		uint32_t cp;
		size_t len = utf8_decode(s + i, n - i, &cp);
		if (len == 0)
			break;
		w += cp == '\n' ? 1 : cp >= 0x20 && cp != 0x7f ? width_of(cp) : 0;
		i += len;
	}
	return w;
}

static int put_part(struct obuf *o, const char *s, size_t n, int room) {
	int cut = part_width(s, n) > room, used = 0;
	if (cut)
		room--;
	for (size_t i = 0; i < n && room >= 0;) {
		uint32_t cp;
		size_t len = utf8_decode(s + i, n - i, &cp);
		if (len == 0)
			break;
		const char *show = s + i;
		size_t sn = len;
		int w = cp >= 0x20 && cp != 0x7f ? width_of(cp) : 0;
		if (cp == '\n') {
			show = "\xe2\x86\xb5";
			sn = 3;
			w = 1;
		}
		if (used + w > room)
			break;
		if (w) {
			ob_addn(o, show, sn);
			used += w;
		}
		i += len;
	}
	if (cut && room >= 0) {
		ob_adds(o, "\xe2\x80\xa6");
		used++;
	}
	return used;
}

static void box_row(struct obuf *out, struct pos *p, int x) {
	ob_adds(out, "\r\n");
	p->row++;
	p->col = 0;
	if (x > 0)
		putf(out, "\x1b[%dC", x);
}

static void box_edge(struct obuf *out, int w, int top, const char *count) {
	const char *line = top ? "\xe2\x96\x81" : "\xe2\x96\x94";
	int n = (int)strlen(count), dashes = w - 2;
	ob_adds(out, BOX_EDGE " ");
	if (n && dashes >= n + 2)
		dashes -= n + 1;
	else
		n = 0;
	for (int i = 0; i < dashes; i++)
		ob_adds(out, line);
	if (n) {
		ob_adds(out, count);
		ob_adds(out, line);
	}
	ob_adds(out, " \x1b[0m");
}

static void put_num(struct obuf *o, int hundredths) {
	char buf[32];
	int a = hundredths < 0 ? -hundredths : hundredths;
	snprintf(buf, sizeof buf, "%s%d.%02d", hundredths < 0 ? "-" : "", a / 100,
	         a % 100);
	ob_adds(o, buf);
}

static void box_layers(struct obuf *out, int w, size_t n, size_t sel,
                       const char *count) {
	ob_adds(out, "\x1b_frost layer 1 below; rect 0 0.50 ");
	put_num(out, w * 100);
	ob_add(out, ' ');
	put_num(out, (int)(n + 1) * 100);
	ob_adds(out, " radius 0.60 fill surface line border 1; rect 0.50 ");
	put_num(out, (int)(sel + 1) * 100);
	ob_add(out, ' ');
	put_num(out, (w - 1) * 100);
	ob_adds(out, " 1.00 radius 0.35 fill color4\x1b\\");
	if (!*count)
		return;
	ob_adds(out, "\x1b_frost layer 2 above; text ");
	put_num(out, w * 100 - 75);
	ob_add(out, ' ');
	put_num(out, (int)(n + 1) * 100 + 50);
	ob_add(out, ' ');
	ob_adds(out, count);
	ob_adds(out, " size 0.50 color dim align right valign top\x1b\\");
}

static void menu_box(struct obuf *out, const struct render_in *in,
                     struct pos *p, int anchor) {
	int tw = 0, dw = 0;
	for (size_t m = 0; m < in->nmenu; m++) {
		const char *t = in->menu[m], *tab = strchr(t, '\t');
		int a = part_width(t, tab ? (size_t)(tab - t) : strlen(t));
		int b = tab ? part_width(tab + 1, strlen(tab + 1)) : 0;
		tw = a > tw ? a : tw;
		dw = b > dw ? b : dw;
	}
	int avail = p->width - 1, border = avail >= 8, frame = border ? 4 : 0;
	int lay = border && in->layers;
	int inner = tw + (dw ? 2 + dw : 0);
	if (inner > avail - frame)
		inner = avail - frame;
	if (inner < 1)
		inner = 1;
	int w = inner + frame, x = anchor - (border ? 2 : 0);
	if (x + w > avail)
		x = avail - w;
	if (x < 0)
		x = 0;
	char count[48] = "";
	if (in->menu_total > in->nmenu)
		snprintf(count, sizeof count, lay ? "%zu/%zu" : " %zu/%zu ",
		         in->menu_first + in->menu_sel + 1, in->menu_total);
	if (lay) {
		box_row(out, p, x);
		box_layers(out, w, in->nmenu, in->menu_sel, count);
	} else if (border) {
		box_row(out, p, x);
		box_edge(out, w, 1, "");
	}
	for (size_t m = 0; m < in->nmenu; m++) {
		const char *t = in->menu[m], *tab = strchr(t, '\t');
		size_t tn = tab ? (size_t)(tab - t) : strlen(t);
		int on = m == in->menu_sel, used;
		box_row(out, p, x);
		if (lay)
			ob_adds(out, on ? "\x1b[0;30m " : "\x1b[0m ");
		else if (border)
			ob_adds(out, BOX_EDGE "\xe2\x96\x95");
		if (!lay)
			ob_adds(out, on ? BOX_ON : BOX_IN);
		if (border)
			ob_add(out, ' ');
		used = put_part(out, t, tn, tab && tw < inner ? tw : inner);
		if (tab && tw + 2 < inner) {
			pad(out, tw + 2 - used);
			if (!on)
				ob_adds(out, BOX_DESC);
			used = tw + 2 +
			       put_part(out, tab + 1, strlen(tab + 1), inner - tw - 2);
		}
		pad(out, inner - used);
		if (lay)
			ob_adds(out, "  ");
		else if (border) {
			ob_add(out, ' ');
			ob_adds(out, BOX_EDGE "\xe2\x96\x8f");
		}
		ob_adds(out, "\x1b[0m");
	}
	if (lay)
		box_row(out, p, x);
	else if (border) {
		box_row(out, p, x);
		box_edge(out, w, 0, count);
	}
	p->col = x + w;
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
	int style = -1, sel = -1, cr = 0, cc = 0, anchor = -1;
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
		if (i == in->menu_at && anchor < 0)
			anchor = p.col < p.width ? p.col : 0;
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
	if (in->nmenu)
		menu_box(out, in, &p, anchor < 0 ? 0 : anchor);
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
