/* Target header, deliberately without the native C++ standard library.
 * Both mutable and const pointers must resolve to the proper overload. */
#include <string.h>
#include <string.h>

template<class A, class B> constexpr bool same = false;
template<class A> constexpr bool same<A, A> = true;

void check_types(char *s, const char *cs, void *p, const void *cp) {
    static_assert(same<decltype(memchr(p, 0, 1)), void *>);
    static_assert(same<decltype(memchr(cp, 0, 1)), const void *>);
    static_assert(same<decltype(strchr(s, 0)), char *>);
    static_assert(same<decltype(strchr(cs, 0)), const char *>);
    static_assert(same<decltype(strrchr(s, 0)), char *>);
    static_assert(same<decltype(strrchr(cs, 0)), const char *>);
    static_assert(same<decltype(strstr(s, cs)), char *>);
    static_assert(same<decltype(strstr(cs, cs)), const char *>);
    static_assert(same<decltype(strpbrk(s, cs)), char *>);
    static_assert(same<decltype(strpbrk(cs, cs)), const char *>);
    static_assert(same<decltype(strlen(cs)), size_t>);
}
