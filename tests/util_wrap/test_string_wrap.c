/* Host-side test for string_wrap() in util.c.
 *
 * Build and run with tests/util_wrap/run.sh (SAN=1 adds AddressSanitizer and
 * UBSAN). The strings are heap-allocated with exactly strlen+1 bytes, so any
 * read past the terminator is reported. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "util.h"

static int failures;

#define CHECK(cond, msg) do { \
	if (!(cond)) { printf("FAIL: %s\n", msg); failures++; } \
	else printf("ok:   %s\n", msg); \
} while (0)

static char *exact_copy(const char *s) {
	size_t n = strlen(s) + 1;
	char *p = malloc(n);
	memcpy(p, s, n);
	return p;
}

/* The function as it was before the fix. It reads past the end of a string
 * that is empty or ends right after a wrapped space, so it is only called on
 * buffers padded with zero bytes, where that read is harmless. Used to prove
 * the fix does not change any result. */
static void old_string_wrap(char *string, size_t max_len, size_t max_lines) {
	char *line = string;

	for (size_t i = 1; i < max_lines; i++) {
		char *p = line;
		char *prev;
		do {
			prev = p;
			p = strchr(prev+1, ' ');
		} while (p && p - line < (int)max_len);

		if (!p && strlen(line) < max_len) break;

		if (prev && prev != line) {
			line = prev + 1;
			*prev = '\n';
		}
	}
	string_truncate(line, max_len);
}

static void wrap_exact(const char *in, size_t max_len, size_t max_lines, char *out, size_t out_size) {
	char *s = exact_copy(in);
	string_wrap(s, max_len, max_lines);
	snprintf(out, out_size, "%s", s);
	free(s);
}

int main(void)
{
	char out[512];

	/* Ordinary wrapping keeps working. */
	wrap_exact("one two three four", 9, 3, out, sizeof out);
	CHECK(!strcmp(out, "one two\nthree\nfour"), "a sentence wraps at word boundaries");

	wrap_exact("short", 40, 3, out, sizeof out);
	CHECK(!strcmp(out, "short"), "a short string is left alone");

	/* These used to read one byte past the end of the string. */
	wrap_exact("", 40, 3, out, sizeof out);
	CHECK(!strcmp(out, ""), "an empty string is accepted");

	/* Exactly MAX_LINE_LEN (52) characters ending in a space, with the callers'
	 * MAX_LINES (3): the space is wrapped away and the next line starts on the
	 * terminator. */
	{
		char in[53];
		memset(in, 'a', 51);
		in[51] = ' ';
		in[52] = '\0';
		wrap_exact(in, 52, 3, out, sizeof out);
		CHECK(!strncmp(out, "aaaa", 4) && strlen(out) == 52, "52 characters ending in a space are accepted (cheat and option text)");
	}

	wrap_exact("aaaa bbbb ", 6, 4, out, sizeof out);
	CHECK(!strncmp(out, "aaaa\nbbbb", 9), "a trailing space after the last word is accepted");

	/* The fix must not change any result: compare with the old function on
	 * many random strings, using padded buffers so that the old one is safe. */
	{
		unsigned long checked = 0, diffs = 0;
		unsigned seed = 12345;
		const char alphabet[] = "ab  c d";

		for (int n = 0; n < 200000; n++) {
			char buf_new[96], buf_old[96];
			size_t len = (size_t)(rand_r(&seed) % 60);
			size_t max_len = 5 + (size_t)(rand_r(&seed) % 40);
			size_t max_lines = 1 + (size_t)(rand_r(&seed) % 4);

			memset(buf_new, 0, sizeof buf_new);
			memset(buf_old, 0, sizeof buf_old);
			for (size_t i = 0; i < len; i++)
				buf_new[i] = buf_old[i] = alphabet[rand_r(&seed) % (sizeof alphabet - 1)];

			string_wrap(buf_new, max_len, max_lines);
			old_string_wrap(buf_old, max_len, max_lines);
			checked++;
			if (memcmp(buf_new, buf_old, sizeof buf_new))
				diffs++;
		}
		printf("compared %lu random strings with the old function, %lu differ\n", checked, diffs);
		CHECK(diffs == 0, "results match the old function on random strings");
	}

	printf("%s\n", failures ? "FAILED" : "PASSED");
	return failures ? 1 : 0;
}
