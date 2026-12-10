/* Host test for the RetroArch .cht parser (cheat.c).
 *
 * cheat.c is included directly so the test can call the static parse_string()
 * on a buffer of exactly the right size, which lets AddressSanitizer see a read
 * past the terminating NUL. The remaining cases go through cheats_load() with
 * real files.
 *
 * Descriptions stay under 27 characters on purpose: longer ones go through
 * string_wrap(), which is outside the scope of this test.
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "libretro.h"

void core_log_cb(enum retro_log_level level, const char *fmt, ...) {
	(void)level;
	(void)fmt;
}

#include "../../cheat.c"

static int failures;

#define CHECK(cond, msg) do { \
	if (!(cond)) { \
		printf("FAIL: %s (%s:%d)\n", msg, __FILE__, __LINE__); \
		failures++; \
	} \
} while (0)

/* Writes exactly len bytes: no terminating newline unless the data has one. */
static struct cheats *load_bytes(const char *data, size_t len) {
	char path[] = "/tmp/cheat_testXXXXXX";
	int fd = mkstemp(path);
	struct cheats *cheats;
	FILE *f;

	if (fd < 0) {
		perror("mkstemp");
		exit(2);
	}
	f = fdopen(fd, "wb");
	fwrite(data, 1, len, f);
	fclose(f);

	cheats = cheats_load(path);
	unlink(path);
	return cheats;
}

static void test_valid_file(void) {
	static const char file[] =
		"cheats = 2\n"
		"\n"
		"cheat0_desc = \"Infinite lives\"\n"
		"cheat0_code = \"ABCD-1234\"\n"
		"cheat0_enable = false\n"
		"\n"
		"cheat1_desc = \"Max gold\"\n"
		"cheat1_code = \"1234+5678\"\n"
		"cheat1_enable = true\n";
	struct cheats *cheats = load_bytes(file, sizeof(file) - 1);

	CHECK(cheats != NULL, "valid file loads");
	if (cheats) {
		CHECK(cheats->count == 2, "valid file has two cheats");
		if (cheats->count == 2) {
			CHECK(!strcmp(cheats->cheats[0].name, "Infinite lives"), "first name");
			CHECK(!strcmp(cheats->cheats[0].code, "ABCD-1234"), "first code");
			CHECK(!cheats->cheats[0].enabled, "first disabled");
			CHECK(!strcmp(cheats->cheats[1].name, "Max gold"), "second name");
			CHECK(cheats->cheats[1].enabled, "second enabled");
		}
	}
	cheats_free(cheats);
}

static void test_escapes(void) {
	static const char file[] =
		"cheats = 1\n"
		"cheat0_desc = \"a\\\"b\\\\c &quot;d\"\n"
		"cheat0_code = \"XY\"\n";
	struct cheats *cheats = load_bytes(file, sizeof(file) - 1);

	CHECK(cheats != NULL && cheats->count == 1, "escaped file loads");
	if (cheats && cheats->count == 1)
		CHECK(!strcmp(cheats->cheats[0].name, "a\"b\\c \"d"), "escapes decoded");
	cheats_free(cheats);
}

/* A backslash with nothing after it must not be treated as an escape. The
 * string below ends in a backslash and then the terminator, as fgets() leaves
 * the last line of a file that has no trailing newline. */
static void test_trailing_backslash_direct(void) {
	static const char text[] = "\"abc\\";
	char *input = malloc(sizeof(text));
	char out[64];

	memcpy(input, text, sizeof(text));
	CHECK(parse_string(input, out, sizeof(out)) != 0, "trailing backslash is an unterminated string");
	CHECK(out[0] == '\0', "output cleared on failure");
	free(input);
}

/* The last line is cut off right after a backslash. The line before it is
 * longer and has a closing quote at a column past the end of the last line, so
 * a parser that steps over the terminator picks that quote up and accepts a
 * string that was never closed. */
static void test_unterminated_last_line_desc(void) {
	static const char file[] =
		"cheats = 1\n"
		"cheat0_code = \"AAAA BBBB CCCC DDDD\"\n"
		"cheat0_desc = \"x\\";
	struct cheats *cheats = load_bytes(file, sizeof(file) - 1);

	CHECK(cheats == NULL, "unterminated description must not produce a cheat");
	cheats_free(cheats);
}

static void test_unterminated_last_line_code(void) {
	static const char file[] =
		"cheats = 1\n"
		"cheat0_desc = \"AAAA BBBB CCCC DDDD\"\n"
		"cheat0_code = \"1\\";
	struct cheats *cheats = load_bytes(file, sizeof(file) - 1);

	CHECK(cheats == NULL, "unterminated code must not produce a cheat");
	cheats_free(cheats);
}

/* A backslash before the newline escapes the newline, so the string is still
 * unterminated. This already worked and has to keep working. */
static void test_backslash_before_newline(void) {
	static const char file[] =
		"cheats = 1\n"
		"cheat0_desc = \"Name\"\n"
		"cheat0_code = \"1\\\n";
	struct cheats *cheats = load_bytes(file, sizeof(file) - 1);

	CHECK(cheats == NULL, "backslash before newline leaves the code unterminated");
	cheats_free(cheats);
}

int main(void) {
	test_valid_file();
	test_escapes();
	test_trailing_backslash_direct();
	test_unterminated_last_line_desc();
	test_unterminated_last_line_code();
	test_backslash_before_newline();

	if (failures) {
		printf("%d check(s) failed\n", failures);
		return 1;
	}
	puts("cheat_test: all checks passed");
	return 0;
}
