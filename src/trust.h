#ifndef HERMIT_TRUST_H
#define HERMIT_TRUST_H

#include <sys/stat.h>

#include "strops.h"

int trusted_file(const char *path, struct stat *st);
int trusted_read(const char *path, size_t max, struct obuf *out);

#endif
