#ifndef HERMIT_RENDER_H
#define HERMIT_RENDER_H

#include <stddef.h>

#include "strops.h"

struct render_in {
	const char *prompt;
	const char *cont;
	const char *text;
	size_t len;
	const unsigned char *st;
	size_t sel_a, sel_b;
	size_t cur;
	int width;
	const char *hint;
	const char *const *menu;
	size_t nmenu;
	size_t menu_sel;
	size_t menu_at;
	size_t menu_first;
	size_t menu_total;
	int layers;
};

struct render_out {
	int cur_row, cur_col;
	int end_row, end_col;
};

int text_width(const char *s);
void render(struct obuf *out, const struct render_in *in, int prev_row,
            struct render_out *ro);

#endif
