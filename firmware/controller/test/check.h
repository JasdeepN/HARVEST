/* Tiny test harness: each CHECK names what broke and the run fails at the end. */
#pragma once
#include <stdio.h>

static int g_failures, g_checks;
static const char *g_test = "";

#define TEST(name) static void name(void)
#define RUN(name) do { g_test = #name; name(); } while (0)
#define CHECK(cond) do { g_checks++; if (!(cond)) { g_failures++; \
    printf("FAIL %s (%s:%d): %s\n", g_test, __FILE__, __LINE__, #cond); } } while (0)
#define CHECK_EQ(a, b) do { long _a = (long)(a), _b = (long)(b); g_checks++; if (_a != _b) { g_failures++; \
    printf("FAIL %s (%s:%d): %s == %s (%ld vs %ld)\n", g_test, __FILE__, __LINE__, #a, #b, _a, _b); } } while (0)
#define DONE() (printf("%d checks, %d failures\n", g_checks, g_failures), g_failures ? 1 : 0)
