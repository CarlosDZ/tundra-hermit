#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include "arena.h"
#include "vars.h"

static void *xmalloc(size_t n) {
	void *p = malloc(n ? n : 1);
	if (!p)
		arena_oom();
	return p;
}

void sl_push(struct strlist *l, const char *s, size_t n) {
	if (l->n + 1 >= l->cap) {
		size_t cap = l->cap ? l->cap * 2 : 8;
		char **v = realloc(l->v, cap * sizeof *v);
		if (!v)
			arena_oom();
		l->v = v;
		l->cap = cap;
	}
	char *c = xmalloc(n + 1);
	memcpy(c, s, n);
	c[n] = '\0';
	l->v[l->n++] = c;
	l->v[l->n] = NULL;
}

void sl_pushs(struct strlist *l, const char *s) { sl_push(l, s, strlen(s)); }

void sl_clear(struct strlist *l) {
	for (size_t i = 0; i < l->n; i++)
		free(l->v[i]);
	l->n = 0;
	if (l->v)
		l->v[0] = NULL;
}

void sl_free(struct strlist *l) {
	sl_clear(l);
	free(l->v);
	l->v = NULL;
	l->cap = 0;
}

static struct scope *scope_new(struct scope *parent) {
	struct scope *s = xmalloc(sizeof *s);
	s->vars = NULL;
	s->parent = parent;
	return s;
}

static void scope_free(struct scope *s) {
	while (s->vars) {
		struct var *next = s->vars->next;
		free(s->vars->name);
		sl_free(&s->vars->val);
		free(s->vars);
		s->vars = next;
	}
	free(s);
}

void vars_init(struct vars *v) { v->global = v->cur = scope_new(NULL); }

void vars_free(struct vars *v) {
	while (v->cur && v->cur != v->global) {
		struct scope *p = v->cur->parent;
		scope_free(v->cur);
		v->cur = p;
	}
	scope_free(v->global);
	v->global = v->cur = NULL;
}

struct scope *scope_push(struct vars *v, struct scope *parent) {
	struct scope *prev = v->cur;
	v->cur = scope_new(parent);
	return prev;
}

void scope_pop(struct vars *v, struct scope *restore) {
	scope_free(v->cur);
	v->cur = restore;
}

int var_valid_name(const char *name) {
	if (!(isalpha((unsigned char)*name) || *name == '_'))
		return 0;
	for (const char *s = name + 1; *s; s++)
		if (!(isalnum((unsigned char)*s) || *s == '_'))
			return 0;
	return 1;
}

static struct var *find_in(struct scope *s, const char *name) {
	for (struct var *x = s->vars; x; x = x->next)
		if (strcmp(x->name, name) == 0)
			return x;
	return NULL;
}

struct var *var_find(struct vars *v, const char *name) {
	for (struct scope *s = v->cur; s; s = s->parent) {
		struct var *x = find_in(s, name);
		if (x)
			return x;
	}
	return NULL;
}

int var_set(struct vars *v, const char *name, char *const *vals, size_t n,
            enum assign_scope scope) {
	if (!var_valid_name(name) || strcmp(name, "status") == 0 ||
	    strcmp(name, "argv") == 0)
		return -1;
	struct var *x =
	    scope == SCOPE_LET ? find_in(v->cur, name) : var_find(v, name);
	if (!x) {
		x = xmalloc(sizeof *x);
		memset(x, 0, sizeof *x);
		x->name = xmalloc(strlen(name) + 1);
		strcpy(x->name, name);
		x->next = v->cur->vars;
		v->cur->vars = x;
	}
	struct strlist nv = {0};
	for (size_t i = 0; i < n; i++)
		sl_pushs(&nv, vals[i]);
	sl_free(&x->val);
	x->val = nv;
	if (scope == SCOPE_EXPORT)
		x->exported = 1;
	return 0;
}

int var_unset(struct vars *v, const char *name) {
	for (struct scope *s = v->cur; s; s = s->parent) {
		for (struct var **pp = &s->vars; *pp; pp = &(*pp)->next) {
			if (strcmp((*pp)->name, name) == 0) {
				struct var *x = *pp;
				*pp = x->next;
				free(x->name);
				sl_free(&x->val);
				free(x);
				return 0;
			}
		}
	}
	return -1;
}

void vars_import(struct vars *v, char *const *envp) {
	struct scope *cur = v->cur;
	v->cur = v->global;
	for (; envp && *envp; envp++) {
		const char *eq = strchr(*envp, '=');
		if (!eq || eq == *envp)
			continue;
		size_t n = (size_t)(eq - *envp);
		char *name = xmalloc(n + 1);
		memcpy(name, *envp, n);
		name[n] = '\0';
		char *val = (char *)eq + 1;
		if (var_valid_name(name))
			var_set(v, name, &val, 1, SCOPE_EXPORT);
		free(name);
	}
	v->cur = cur;
}

static int seen(struct strlist *names, const char *name) {
	for (size_t i = 0; i < names->n; i++)
		if (strcmp(names->v[i], name) == 0)
			return 1;
	return 0;
}

char **vars_environ(struct vars *v) {
	struct strlist names = {0}, env = {0};
	for (struct scope *s = v->cur; s; s = s->parent) {
		for (struct var *x = s->vars; x; x = x->next) {
			if (seen(&names, x->name))
				continue;
			sl_pushs(&names, x->name);
			if (!x->exported)
				continue;
			size_t len = strlen(x->name) + 2;
			for (size_t i = 0; i < x->val.n; i++)
				len += strlen(x->val.v[i]) + 1;
			char *e = xmalloc(len);
			char *p = stpcpy(stpcpy(e, x->name), "=");
			for (size_t i = 0; i < x->val.n; i++) {
				if (i)
					*p++ = ' ';
				p = stpcpy(p, x->val.v[i]);
			}
			sl_pushs(&env, e);
			free(e);
		}
	}
	sl_free(&names);
	if (!env.v) {
		env.v = xmalloc(sizeof *env.v);
		env.v[0] = NULL;
	}
	return env.v;
}

void vars_environ_free(char **env) {
	if (!env)
		return;
	for (char **p = env; *p; p++)
		free(*p);
	free(env);
}
