#ifndef HERMIT_LINE_H
#define HERMIT_LINE_H

#include <termios.h>

#include "edit.h"
#include "history.h"
#include "sources.h"
#include "strops.h"
#include "vars.h"

struct shell;

enum { LINE_OK, LINE_EOF, LINE_CANCEL };

struct line {
	struct edit ed;
	struct strlist hist;
	struct obuf in;
	int prev_row;
	int width;
	int rows;
	int shape;
	struct history file;
	struct termios saved;
	struct sources src;
	struct shell *sh;
	int ran;
	int layers;
	char *cmdfile;
};

void line_init(struct line *l, const char *home);
void line_free(struct line *l);
void line_cmdfile(struct line *l, struct shell *s);
int line_read(struct line *l, struct shell *s, const char *prompt,
              struct obuf *out);

#endif
