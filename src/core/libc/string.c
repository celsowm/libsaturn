/* Apply this to the inline memory kernels too, before including them.
 * A libc primitive must never be rewritten as a call to itself. */
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC optimize ("no-tree-loop-distribute-patterns")
#endif

#define LIBSATURN_LIBC_IMPLEMENTATION /* plain names: this file defines them */
#include <string.h>
#include <stdint.h>
#include "src/core/memory/bytes.h"

void *memcpy(void *dest, const void *src, size_t n) {
    return saturn_copy_bytes(dest, src, n);
}

void *memset(void *dest, int c, size_t n) {
    return saturn_fill_bytes(dest, c, n);
}

void *memmove(void *dest, const void *src, size_t n) {
    unsigned char *d = dest;
    const unsigned char *s = src;
    if (!n || d == s) return dest;
    /* Integer address comparison avoids relational comparison of unrelated
     * objects. The subtraction cannot wrap in this branch. */
    if ((uintptr_t)d > (uintptr_t)s) {
        if ((uintptr_t)d - (uintptr_t)s >= n)
            return saturn_copy_bytes(dest, src, n);
        while (n) { --n; d[n] = s[n]; }
    } else {
        if ((uintptr_t)s - (uintptr_t)d >= n)
            return saturn_copy_bytes(dest, src, n);
        for (size_t i = 0; i < n; ++i) d[i] = s[i];
    }
    return dest;
}

int memcmp(const void *a, const void *b, size_t n) {
    const unsigned char *x = a, *y = b;
    for (size_t i = 0; i < n; ++i)
        if (x[i] != y[i]) return (int)x[i] - (int)y[i];
    return 0;
}

void *memchr(const void *s, int c, size_t n) {
    const unsigned char *p = s;
    for (size_t i = 0; i < n; ++i)
        if (p[i] == (unsigned char)c) return (void *)(p + i);
    return NULL;
}

size_t strlen(const char *s) {
    size_t n = 0;
    while (s[n]) ++n;
    return n;
}

size_t strnlen(const char *s, size_t maxlen) {
    size_t n = 0;
    while (n < maxlen && s[n]) ++n;
    return n;
}

char *strcpy(char *dest, const char *src) {
    char *d = dest;
    while ((*d++ = *src++) != '\0') {}
    return dest;
}

char *strncpy(char *dest, const char *src, size_t n) {
    size_t i = 0;
    for (; i < n && src[i]; ++i) dest[i] = src[i];
    for (; i < n; ++i) dest[i] = '\0';
    return dest;
}

char *strcat(char *dest, const char *src) {
    strcpy(dest + strlen(dest), src);
    return dest;
}

char *strncat(char *dest, const char *src, size_t n) {
    char *d = dest + strlen(dest);
    size_t i = 0;
    while (i < n && src[i]) { d[i] = src[i]; ++i; }
    d[i] = '\0';
    return dest;
}

int strcmp(const char *a, const char *b) {
    while (*a && *a == *b) { ++a; ++b; }
    return (int)(unsigned char)*a - (int)(unsigned char)*b;
}

int strncmp(const char *a, const char *b, size_t n) {
    for (size_t i = 0; i < n; ++i) {
        unsigned char x = (unsigned char)a[i], y = (unsigned char)b[i];
        if (x != y) return (int)x - (int)y;
        if (!x) return 0;
    }
    return 0;
}

int strcoll(const char *a, const char *b) {
    return strcmp(a, b); /* C locale only */
}

size_t strxfrm(char *dest, const char *src, size_t n) {
    size_t len = strlen(src);
    if (n) {
        size_t copy = len < n ? len + 1 : n;
        memcpy(dest, src, copy);
    }
    return len;
}

char *strchr(const char *s, int c) {
    unsigned char ch = (unsigned char)c;
    for (;;) {
        if ((unsigned char)*s == ch) return (char *)s;
        if (!*s) return NULL;
        ++s;
    }
}

char *strrchr(const char *s, int c) {
    const char *last = NULL;
    unsigned char ch = (unsigned char)c;
    do {
        if ((unsigned char)*s == ch) last = s;
    } while (*s++);
    return (char *)last;
}

char *strstr(const char *haystack, const char *needle) {
    if (!*needle) return (char *)haystack;
    for (; *haystack; ++haystack) {
        const char *h = haystack, *n = needle;
        while (*n && *h && *h == *n) { ++h; ++n; }
        if (!*n) return (char *)haystack;
    }
    return NULL;
}

static int contains(const char *set, unsigned char c) {
    for (; *set; ++set) if ((unsigned char)*set == c) return 1;
    return 0;
}

size_t strspn(const char *s, const char *accept) {
    size_t i = 0;
    while (s[i] && contains(accept, (unsigned char)s[i])) ++i;
    return i;
}

size_t strcspn(const char *s, const char *reject) {
    size_t i = 0;
    while (s[i] && !contains(reject, (unsigned char)s[i])) ++i;
    return i;
}

char *strpbrk(const char *s, const char *accept) {
    s += strcspn(s, accept);
    return *s ? (char *)s : NULL;
}

char *strtok_r(char *s, const char *delim, char **saveptr) {
    if (!s) s = *saveptr;
    if (!s) return NULL;
    s += strspn(s, delim);
    if (!*s) { *saveptr = s; return NULL; }
    char *end = s + strcspn(s, delim);
    if (*end) *end++ = '\0';
    *saveptr = end;
    return s;
}

char *strtok(char *s, const char *delim) {
    static char *state;
    return strtok_r(s, delim, &state);
}

size_t strlcpy(char *dest, const char *src, size_t size) {
    size_t len = strlen(src);
    if (size) {
        size_t n = len < size - 1 ? len : size - 1;
        memcpy(dest, src, n);
        dest[n] = '\0';
    }
    return len;
}

size_t strlcat(char *dest, const char *src, size_t size) {
    size_t dlen = strnlen(dest, size), slen = strlen(src);
    if (dlen < size) {
        size_t room = size - dlen - 1;
        size_t n = slen < room ? slen : room;
        memcpy(dest + dlen, src, n);
        dest[dlen + n] = '\0';
    }
    return dlen + slen;
}

char *strerror(int errnum) {
    /* Only errno values defined by the current freestanding runtime. */
    if (errnum == 0) return (char *)"Success";
    if (errnum == 22) return (char *)"Invalid argument";
    return (char *)"Unknown error";
}
