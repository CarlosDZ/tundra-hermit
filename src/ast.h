#ifndef HERMIT_AST_H
#define HERMIT_AST_H

#include <stddef.h>

enum part_kind {
	PART_LIT,
	PART_VAR,
	PART_PARAM,
	PART_SUB,
	PART_ARITH,
	PART_TILDE,
	PART_DQ,
	PART_QUAL,
};

enum param_op {
	PARAM_PLAIN,
	PARAM_LEN,
	PARAM_DEFAULT,
	PARAM_ASSIGN,
	PARAM_ERROR,
	PARAM_ALT,
	PARAM_SUFFIX,
	PARAM_LSUFFIX,
	PARAM_PREFIX,
	PARAM_LPREFIX,
};

struct word;
struct node;

struct part {
	enum part_kind kind;
	struct part *next;
	char *text;
	size_t len;
	int quoted;
	char *index;
	enum param_op op;
	int colon;
	struct word *arg;
	struct node *sub;
	struct part *inner;
};

struct word {
	struct part *parts;
	struct word *next;
	int line, col;
};

enum redir_kind {
	REDIR_IN,
	REDIR_OUT,
	REDIR_APPEND,
	REDIR_DUP,
	REDIR_CLOSE,
	REDIR_BOTH,
	REDIR_BOTH_APPEND,
	REDIR_HEREDOC,
	REDIR_HERESTRING,
};

struct redir {
	enum redir_kind kind;
	int fd, to;
	struct word *target;
	char *delim;
	int strip, literal;
	struct redir *next;
	int line, col;
};

enum assign_scope { SCOPE_NEAREST, SCOPE_LET, SCOPE_EXPORT };

struct assign {
	char *name;
	struct word *value;
	int list;
	struct assign *next;
};

enum node_kind {
	NODE_CMD,
	NODE_ASSIGN,
	NODE_PIPE,
	NODE_AND,
	NODE_OR,
	NODE_NOT,
	NODE_SEQ,
	NODE_BG,
	NODE_BLOCK,
	NODE_SUBSHELL,
	NODE_IF,
	NODE_FOR,
	NODE_CFOR,
	NODE_WHILE,
	NODE_SWITCH,
	NODE_CASE,
	NODE_FN,
};

struct node {
	enum node_kind kind;
	int line, col;
	struct node *next;
	struct assign *env;
	struct word *words;
	struct redir *redirs;
	struct node *a, *b, *c;
	char *name;
	char *init, *cond, *step;
	char *text;
	int flag;
};

#endif
