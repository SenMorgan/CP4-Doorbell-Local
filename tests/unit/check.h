/* A test is a void function full of CHECKs; main() runs them and returns check_summary(). */
#ifndef CP4_CHECK_H
#define CP4_CHECK_H

#include <stdio.h>
#include <string.h>

static int check_failures, check_count;
static const char *check_test = "";

#define CHECK(cond) do { check_count++; if (!(cond)) { check_failures++; \
    printf("%s:%d: %s: %s\n", __FILE__, __LINE__, check_test, #cond); } } while (0)
#define CHECK_INT(expected, actual) do { long long e_ = (long long)(expected), a_ = (long long)(actual); \
    check_count++; if (e_ != a_) { check_failures++; printf("%s:%d: %s: %s is %lld, expected %lld\n", \
    __FILE__, __LINE__, check_test, #actual, a_, e_); } } while (0)
#define CHECK_STR(expected, actual) do { const char *e_ = (expected), *a_ = (actual); check_count++; \
    if (!a_ || strcmp(e_, a_)) { check_failures++; printf("%s:%d: %s: %s is\n  %s\nexpected\n  %s\n", \
    __FILE__, __LINE__, check_test, #actual, a_ ? a_ : "(null)", e_); } } while (0)
#define RUN(fn) do { check_test = #fn; fn(); } while (0)

static int check_summary(void) {
    printf("%d checks, %d failed\n", check_count, check_failures);
    return check_failures ? 1 : 0;
}

#endif
