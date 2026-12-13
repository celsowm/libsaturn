#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>

/* Explicit declarations preserve access to the native libc for comparison. */
void *sat_test_memcpy(void *, const void *, size_t);
void *sat_test_memmove(void *, const void *, size_t);
void *sat_test_memset(void *, int, size_t);
int sat_test_memcmp(const void *, const void *, size_t);
void *sat_test_memchr(const void *, int, size_t);
size_t sat_test_strlen(const char *);
size_t sat_test_strnlen(const char *, size_t);
char *sat_test_strcpy(char *, const char *);
char *sat_test_strncpy(char *, const char *, size_t);
char *sat_test_strcat(char *, const char *);
char *sat_test_strncat(char *, const char *, size_t);
int sat_test_strcmp(const char *, const char *);
int sat_test_strncmp(const char *, const char *, size_t);
int sat_test_strcoll(const char *, const char *);
size_t sat_test_strxfrm(char *, const char *, size_t);
char *sat_test_strchr(const char *, int);
char *sat_test_strrchr(const char *, int);
char *sat_test_strstr(const char *, const char *);
size_t sat_test_strspn(const char *, const char *);
size_t sat_test_strcspn(const char *, const char *);
char *sat_test_strpbrk(const char *, const char *);
char *sat_test_strtok(char *, const char *);
char *sat_test_strtok_r(char *, const char *, char **);
size_t sat_test_strlcpy(char *, const char *, size_t);
size_t sat_test_strlcat(char *, const char *, size_t);
char *sat_test_strerror(int);

static int sign(int n) { return (n > 0) - (n < 0); }

int main(void) {
    _Alignas(4) unsigned char a[96], b[96], src[96];
    for (size_t i = 0; i < sizeof(src); ++i) src[i] = (unsigned char)(i * 19);
    for (size_t d = 0; d < 12; ++d)
        for (size_t s = 0; s < 12; ++s)
            for (size_t n = 0; n <= 64; ++n) {
                memset(a, 0xa5, sizeof(a)); memset(b, 0xa5, sizeof(b));
                assert(sat_test_memcpy(a+d, src+s, n) == a+d);
                memcpy(b+d, src+s, n);
                assert(memcmp(a,b,sizeof(a)) == 0);
                assert(sat_test_memset(a+d, 0x187, n) == a+d);
                memset(b+d, 0x187, n);
                assert(memcmp(a,b,sizeof(a)) == 0);
                memcpy(a,src,sizeof(a)); memcpy(b,src,sizeof(b));
                assert(sat_test_memmove(a+d,a+s,n) == a+d);
                memmove(b+d,b+s,n);
                assert(memcmp(a,b,sizeof(a)) == 0);
                assert(sign(sat_test_memcmp(a+d,src+s,n)) == sign(memcmp(a+d,src+s,n)));
                assert(sat_test_memchr(src+s, 0x113, n) == memchr(src+s,0x113,n));
            }

    const char *words[] = {"", "a", "abc", "ababa", "abcabc", "\xff\x80", "a,b;;c", "Saturn"};
    for (size_t i = 0; i < sizeof(words)/sizeof(words[0]); ++i) {
        const char *x = words[i];
        assert(sat_test_strlen(x) == strlen(x));
        for (int c = 0; c < 256; ++c) {
            assert(sat_test_strchr(x,c) == strchr(x,c));
            assert(sat_test_strrchr(x,c) == strrchr(x,c));
        }
        for (size_t j = 0; j < sizeof(words)/sizeof(words[0]); ++j) {
            const char *y = words[j];
            assert(sign(sat_test_strcmp(x,y)) == sign(strcmp(x,y)));
            assert(sign(sat_test_strcoll(x,y)) == sign(strcoll(x,y)));
            assert(sat_test_strstr(x,y) == strstr(x,y));
            assert(sat_test_strspn(x,y) == strspn(x,y));
            assert(sat_test_strcspn(x,y) == strcspn(x,y));
            assert(sat_test_strpbrk(x,y) == strpbrk(x,y));
            for (size_t n = 0; n < 12; ++n) {
                assert(sign(sat_test_strncmp(x,y,n)) == sign(strncmp(x,y,n)));
                assert(sat_test_strnlen(x,n) == (strlen(x)<n?strlen(x):n));
                memset(a,0xa5,sizeof(a)); memset(b,0xa5,sizeof(b));
                assert(sat_test_strncpy((char*)a,x,n) == (char*)a);
                strncpy((char*)b,x,n);
                assert(memcmp(a,b,sizeof(a)) == 0);
                sat_test_strcpy((char*)a,x); strcpy((char*)b,x);
                assert(sat_test_strncat((char*)a,y,n) == (char*)a);
                strncat((char*)b,y,n);
                assert(memcmp(a,b,sizeof(a)) == 0);
            }
        }
    }
    char buf[16], other[16], *sa = NULL, *sb = NULL;
    assert(sat_test_strcpy(buf,"abc") == buf);
    assert(sat_test_strcat(buf,"def") == buf && strcmp(buf,"abcdef") == 0);
    assert(sat_test_strxfrm(NULL,"abc",0) == 3);
    assert(sat_test_strxfrm(buf,"abc",sizeof(buf)) == 3 && strcmp(buf,"abc") == 0);
    assert(sat_test_strlcpy(buf,"abcdef",4) == 6 && strcmp(buf,"abc") == 0);
    assert(sat_test_strlcpy(NULL,"abc",0) == 3);
    assert(sat_test_strlcat(buf,"xyz",5) == 6 && strcmp(buf,"abcx") == 0);
    assert(sat_test_strlcat(buf,"z",2) == 3 && strcmp(buf,"abcx") == 0);
    strcpy(buf,",,a;b;;c"); strcpy(other,"1:2");
    assert(strcmp(sat_test_strtok_r(buf,",;",&sa),"a") == 0);
    assert(strcmp(sat_test_strtok_r(other,":",&sb),"1") == 0);
    assert(strcmp(sat_test_strtok_r(NULL,",;",&sa),"b") == 0);
    assert(strcmp(sat_test_strtok_r(NULL,":",&sb),"2") == 0);
    assert(strcmp(sat_test_strtok_r(NULL,",;",&sa),"c") == 0);
    assert(sat_test_strtok_r(NULL,",;",&sa) == NULL);
    strcpy(buf,"a,b");
    assert(strcmp(sat_test_strtok(buf,","),"a") == 0);
    assert(strcmp(sat_test_strtok(NULL,","),"b") == 0);
    assert(sat_test_strtok(NULL,",") == NULL);
    assert(strcmp(sat_test_strerror(22),"Invalid argument") == 0);
    assert(*sat_test_strerror(-1));
    puts("libsaturn string: all checks passed");
    return 0;
}
