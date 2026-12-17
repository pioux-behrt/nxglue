// tests/crossstub/stdlib.h: just what the Windows back-end file uses, for tools/cross_check.sh (no C library on the include path).
#ifndef CROSSSTUB_STDLIB_H
#define CROSSSTUB_STDLIB_H
#include <stddef.h>
void *malloc(size_t n);
void free(void *p);
#endif
