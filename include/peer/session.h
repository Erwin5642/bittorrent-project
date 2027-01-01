#ifndef SESSION_H
#define SESSION_H

#include <stddef.h>

/**
 * @file session.h
 * @brief Splitting of client command lines in session mode (`--interactive` and `--batch`).
 */

/** Ceiling on tokens accepted in a session command line. */
#define SESSION_ARGV_MAX 32

/** Maximum length of a session command line, including the NUL. */
#define SESSION_LINE_MAX 2048

/**
 * @brief Splits @p line into tokens separated by space or tab, without allocating.
 *
 * Double quotes group a token containing spaces (`upload "my file.pdf"`); the
 * quotes are not part of the token. There is no backslash escaping. The end of
 * line (`\n` or `\r\n`) is discarded. An empty quoted token (`""`) is valid.
 *
 * @param line Line edited in place: separators become NUL and @p argv points into it.
 * @param argv Destination for the pointers; the caller allocates @p cap slots.
 * @param cap Capacity of @p argv.
 * @return Number of tokens, 0 for an empty or comment-only (`#`) line,
 *         or -1 if there is an unclosed quote or more than @p cap tokens.
 */
int session_split(char *line, char **argv, size_t cap);

#endif
