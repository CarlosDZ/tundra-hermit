#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "arena.h"
#include "trust.h"

static int trusted_stat(const struct stat *st) {
	return (st->st_uid == 0 || st->st_uid == getuid()) &&
	       !(st->st_mode & (S_IWGRP | S_IWOTH));
}

int trusted_file(const char *path, struct stat *st) {
	if (stat(path, st) < 0 || !S_ISREG(st->st_mode) || !trusted_stat(st))
		return 0;
	char *dir = xstrdup(path);
	char *slash = strrchr(dir, '/');
	struct stat ds;
	int ok = 1;
	if (slash) {
		*slash = '\0';
		ok = stat(*dir ? dir : "/", &ds) == 0 && trusted_stat(&ds);
	}
	free(dir);
	return ok;
}

int trusted_read(const char *path, size_t max, struct obuf *out) {
	struct stat st;
	if (!trusted_file(path, &st) || (size_t)st.st_size > max)
		return -1;
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return -1;
	char buf[8192];
	int rc = 0;
	for (;;) {
		ssize_t r = read(fd, buf, sizeof buf);
		if (r < 0 && errno == EINTR)
			continue;
		if (r < 0 || out->n + (size_t)(r > 0 ? r : 0) > max) {
			rc = -1;
			break;
		}
		if (r == 0)
			break;
		ob_addn(out, buf, (size_t)r);
	}
	close(fd);
	return rc;
}
