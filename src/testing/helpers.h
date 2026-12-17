/*
 * What the Testing panel's commands do with sh, grep, find and sed on Linux, done by t-code itself for
 * Windows, which has none of them: "t-code --test-helper NAME ARGS..." (frameworks.c makes the command
 * line). GLib-only; it runs in the current folder and returns the exit status.
 */
#pragma once

#include <glib.h>

/* NAME and its arguments (argv[0] is NAME):
 *   junit-list REGEX                    the lines of the Java files that match REGEX that the JUnit listing
 *                                       reads, as grep -Hn prints them ("./a/B.java:12:text")
 *   junit-run REPORT TESTS PORT [ARG...] Maven's or Gradle's test run (TESTS: Maven's -Dtest, PORT: the JDWP
 *                                       port, both may be empty; ARG: Gradle's --tests), its reports in REPORT
 *   ctest-run DIR REPORT [REGEX [FILTER]] cmake --build DIR, then ctest with JUnit's report (GoogleTest's
 *                                       in REPORT.gtest/, FILTER its cases)
 *   gtest-list PROGRAM [ARG...]         PROGRAM's --gtest_list_tests when it is linked with GoogleTest
 * 2 when NAME or its arguments are wrong. */
int test_helper(int argc, char **argv);

/* For the tests: whether a program's bytes look like GoogleTest's; the report of the JUnit report files
 * under dir written at or after since (seconds since 1970) for maven or else Gradle. */
gboolean test_helper_is_gtest(const char *bytes, gsize length);
char *test_helper_junit_report(const char *dir, gboolean maven, gint64 since);
