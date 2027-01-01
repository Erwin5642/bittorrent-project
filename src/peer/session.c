/*
 * session.c — splits client command lines in session mode.
 * Pure code (no networking), so it can be tested on its own in tests/peer/test_session.c.
 */
#include "../../include/peer/session.h"

#include <string.h>

static int is_blank(char c) {
	return c == ' ' || c == '\t';
}

/* Returns the number of tokens, 0 if the line is empty or a comment, -1 on error. */
int session_split(char *line, char **argv, size_t cap) {
	char *p;
	size_t n = 0;
	size_t len;

	if (!line || !argv || cap == 0)
		return -1;

	len = strlen(line);
	while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r'))
		line[--len] = '\0';

	p = line;
	for (;;) {
		char *out;

		while (is_blank(*p))
			p++;
		if (*p == '\0')
			break;
		if (n == 0 && *p == '#')
			return 0;
		if (n == cap)
			return -1;

		argv[n++] = p;
		out = p;
		if (*p == '"') {
			/* quoted token: runs to the closing quote */
			p++;
			argv[n - 1] = out;
			while (*p != '"') {
				if (*p == '\0')
					return -1;
				*out++ = *p++;
			}
			p++;
			if (*p != '\0' && !is_blank(*p))
				return -1; /* text stuck to the closing quote */
			*out = '\0';
			if (*p != '\0')
				p++;
			continue;
		}
		while (*p != '\0' && !is_blank(*p))
			p++;
		if (*p != '\0')
			*p++ = '\0';
	}
	return (int)n;
}
