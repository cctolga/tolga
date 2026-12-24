#pragma once
// A very small test helper: CHECK(x) notes a failure and goes on; main returns failures().
#include <cstdio>

inline int& failures() {
    static int n = 0;
    return n;
}
#define CHECK(x)                                                                    \
    do {                                                                            \
        if (x) {                                                                    \
            std::printf("  ok    %s\n", #x);                                        \
        } else {                                                                    \
            std::printf("  FAIL  %s  (%s:%d)\n", #x, __FILE__, __LINE__);           \
            ++failures();                                                           \
        }                                                                           \
    } while (0)
#define CHECK_EQ(a, b)                                                                                   \
    do {                                                                                                 \
        const auto va = (a);                                                                             \
        const auto vb = (b);                                                                             \
        if (va == vb) {                                                                                  \
            std::printf("  ok    %s == %s\n", #a, #b);                                                   \
        } else {                                                                                         \
            std::printf("  FAIL  %s == %s  (%s:%d)\n", #a, #b, __FILE__, __LINE__);                      \
            ++failures();                                                                                \
        }                                                                                                \
    } while (0)
inline int finish(const char* name) {
    if (failures()) std::printf("%s: %d check(s) failed\n", name, failures());
    else std::printf("%s: all checks passed\n", name);
    return failures() ? 1 : 0;
}
