#ifndef LIBSATURN_LIBC_STRING_H
#define LIBSATURN_LIBC_STRING_H

/* Freestanding C99/C11 string API. This include directory is target-only. */
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

void *memcpy(void *dest, const void *src, size_t n);
void *memmove(void *dest, const void *src, size_t n);
void *memset(void *dest, int c, size_t n);
int memcmp(const void *a, const void *b, size_t n);
size_t strlen(const char *s);
char *strcpy(char *dest, const char *src);
char *strncpy(char *dest, const char *src, size_t n);
char *strcat(char *dest, const char *src);
char *strncat(char *dest, const char *src, size_t n);
int strcmp(const char *a, const char *b);
int strncmp(const char *a, const char *b, size_t n);
int strcoll(const char *a, const char *b);
size_t strxfrm(char *dest, const char *src, size_t n);
size_t strspn(const char *s, const char *accept);
size_t strcspn(const char *s, const char *reject);
char *strtok(char *s, const char *delim);
char *strerror(int errnum);

/* Useful non-ISO extensions. */
size_t strnlen(const char *s, size_t maxlen);
char *strtok_r(char *s, const char *delim, char **saveptr);
size_t strlcpy(char *dest, const char *src, size_t size);
size_t strlcat(char *dest, const char *src, size_t size);

#ifndef __cplusplus
/* -ffreestanding stops the compiler from knowing these by name, which turns
 * a copy of four bytes into a call. Calls by name go through the builtins:
 * small known sizes become moves, the rest still calls the functions. */
#ifndef LIBSATURN_LIBC_IMPLEMENTATION
#define memcpy(dest, src, n) __builtin_memcpy(dest, src, n)
#define memset(dest, c, n) __builtin_memset(dest, c, n)
#endif
void *memchr(const void *s, int c, size_t n);
char *strchr(const char *s, int c);
char *strrchr(const char *s, int c);
char *strstr(const char *haystack, const char *needle);
char *strpbrk(const char *s, const char *accept);
#else
} /* extern "C" */
/* Preserve constness in C++; all overloads resolve to the same SH-2
 * C ABI symbols using the GCC assembler-name extension. */
extern "C++" {
void *memchr(void *, int, size_t) __asm__("memchr");
const void *memchr(const void *, int, size_t) __asm__("memchr");
char *strchr(char *, int) __asm__("strchr");
const char *strchr(const char *, int) __asm__("strchr");
char *strrchr(char *, int) __asm__("strrchr");
const char *strrchr(const char *, int) __asm__("strrchr");
char *strstr(char *, const char *) __asm__("strstr");
const char *strstr(const char *, const char *) __asm__("strstr");
char *strpbrk(char *, const char *) __asm__("strpbrk");
const char *strpbrk(const char *, const char *) __asm__("strpbrk");
}
#endif
#endif
