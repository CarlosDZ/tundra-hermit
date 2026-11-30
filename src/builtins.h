#ifndef HERMIT_BUILTINS_H
#define HERMIT_BUILTINS_H

struct shell;

typedef int (*builtin_fn)(struct shell *s, int argc, char **argv);

struct builtin {
	const char *name;
	builtin_fn fn;
};

const struct builtin *builtin_find(const char *name);

#endif
