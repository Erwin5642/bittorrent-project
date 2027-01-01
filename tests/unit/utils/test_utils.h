#ifndef TEST_UTILS_H
#define TEST_UTILS_H

/**
 * @file test_utils.h
 * @brief Helpers shared by the unit tests.
 */

/**
 * @brief Counts an assertion and logs a failure to stderr if @p cond is false.
 * @param cond Condition expected to be true.
 * @param msg Message printed on failure.
 */
void expect(int cond, const char *msg);

/**
 * @brief Prints the summary and returns the test process exit code.
 * @return 0 if all passed, 1 on any failure.
 */
int test_report(void);

#endif
