// tests/crossstub/string.h: just what the Windows back-end file uses, for tools/cross_check.sh.
#ifndef CROSSSTUB_STRING_H
#define CROSSSTUB_STRING_H
#include <stddef.h>
void *memset(void *p, int c, size_t n);
size_t strlen(const char *s);
int strcmp(const char *a, const char *b);
int strncmp(const char *a, const char *b, size_t n);
char *strcpy(char *d, const char *s);
char *strcat(char *d, const char *s);
#endif
