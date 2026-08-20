/* Minimal unit test harness: no external dependencies, C89-friendly. */

#ifndef VTTEST_H
#define VTTEST_H

#include <stdio.h>
#include <string.h>

extern int vt_tests_run;
extern int vt_checks_failed;
extern const char *vt_current_test;

#define VT_FAIL(fmt, ...)						\
  do {									\
    vt_checks_failed++;							\
    printf("  FAIL %s:%d: " fmt "\n", __FILE__, __LINE__, __VA_ARGS__);	\
  } while (0)

#define CHECK(cond)							\
  do {									\
    if (!(cond)) VT_FAIL("%s", #cond);					\
  } while (0)

#define CHECK_INT(actual, expected)					\
  do {									\
    long vt_a = (long)(actual), vt_e = (long)(expected);		\
    if (vt_a != vt_e)							\
      VT_FAIL("%s: expected %ld, got %ld", #actual, vt_e, vt_a);		\
  } while (0)

#define CHECK_STR(actual, expected)					\
  do {									\
    const char *vt_a = (actual), *vt_e = (expected);			\
    if (vt_a == NULL || strcmp(vt_a, vt_e) != 0)			\
      VT_FAIL("%s: expected \"%s\", got \"%s\"", #actual, vt_e,		\
	      vt_a ? vt_a : "(null)");					\
  } while (0)

#endif /* VTTEST_H */
