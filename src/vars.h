#ifndef HERMIT_VARS_H
#define HERMIT_VARS_H

#include <stddef.h>

#include "ast.h"

struct strlist {
	char **v;
	size_t n, cap;
};

void sl_push(struct strlist *l, const char *s, size_t n);
void sl_pushs(struct strlist *l, const char *s);
void sl_clear(struct strlist *l);
void sl_free(struct strlist *l);

struct var {
	char *name;
	struct strlist val;
	int exported;
	struct var *next;
};

struct scope {
	struct var *vars;
	struct scope *parent;
};

struct vars {
	struct scope *global, *cur;
};

void vars_init(struct vars *v);
void vars_free(struct vars *v);
struct scope *scope_push(struct vars *v, struct scope *parent);
void scope_pop(struct vars *v, struct scope *restore);
int var_valid_name(const char *name);
struct var *var_find(struct vars *v, const char *name);
int var_set(struct vars *v, const char *name, char *const *vals, size_t n,
            enum assign_scope scope);
int var_unset(struct vars *v, const char *name);
void vars_import(struct vars *v, char *const *envp);
char **vars_environ(struct vars *v);
void vars_environ_free(char **env);

#endif
