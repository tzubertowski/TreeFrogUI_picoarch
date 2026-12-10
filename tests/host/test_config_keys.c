/* Host-side test for key matching and file reading in config.c's reader.
 * Build with tests/host/run.sh; it uses AddressSanitizer by default, which is
 * what catches a buffer that is not NUL-terminated. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "config.h"
#include "main.h"
#include "options.h"

extern char stub_set_key[64];
extern char stub_set_value[64];

static int failures;

#define CHECK(cond, msg) do { \
	if (!(cond)) { printf("FAIL: %s\n", msg); failures++; } \
	else printf("ok:   %s\n", msg); \
} while (0)

int main(void)
{
	/* A key that is only the tail of another key must not match it. */
	show_fps = 0;
	config_read("xshow_fps = 1\n");
	CHECK(show_fps == 0, "\"xshow_fps\" does not set show_fps");

	show_fps = 0;
	config_read("show_fps = 1\n");
	CHECK(show_fps == 1, "\"show_fps\" at the start of the text is read");

	show_fps = 0;
	config_read("show_cpu = 1\nshow_fps = 1\n");
	CHECK(show_fps == 1, "\"show_fps\" on a later line is read");

	show_fps = 0;
	config_read("show_cpu = 1\r\nshow_fps = 1\r\n");
	CHECK(show_fps == 1, "CRLF line endings are accepted");

	show_fps = 0;
	config_read("  \tshow_fps = 1\n");
	CHECK(show_fps == 1, "blanks before the key are accepted");

	/* A tail-matching line first must not hide the real line after it. */
	show_fps = 0;
	config_read("xshow_fps = 0\nshow_fps = 1\n");
	CHECK(show_fps == 1, "the real line is found after a tail-matching one");

	/* Core options go through the same lookup. */
	static struct core_option_entry entries[1];
	static char key[] = "frameskip";
	entries[0].key = key;
	core_options.len = 1;
	core_options.entries = entries;

	stub_set_key[0] = stub_set_value[0] = 0;
	config_read("gpsp_frameskip = 3\nframeskip = 1\n");
	CHECK(strcmp(stub_set_key, "frameskip") == 0 && strcmp(stub_set_value, "1") == 0,
	      "core option \"frameskip\" is not read from \"gpsp_frameskip\"");

	stub_set_key[0] = stub_set_value[0] = 0;
	config_read("gpsp_frameskip = 3\n");
	CHECK(stub_set_key[0] == 0, "core option is left alone when only a longer key exists");

	/* A string value must not keep the '\r' of a CRLF line ending. */
	stub_set_key[0] = stub_set_value[0] = 0;
	config_read("show_fps = 1\r\nframeskip = 2\r\nshow_cpu = 1\r\n");
	CHECK(strcmp(stub_set_value, "2") == 0, "core option value has no trailing CR on a CRLF file");

	/* A UTF-8 byte order mark in front of the first line is not part of its key. */
	show_fps = 0;
	config_read("\xEF\xBB\xBF" "show_fps = 1\n");
	CHECK(show_fps == 1, "first key is read behind a UTF-8 byte order mark");

	show_fps = 0;
	show_cpu = 0;
	config_read("\xEF\xBB\xBF" "show_cpu = 1\nshow_fps = 1\n");
	CHECK(show_cpu == 1 && show_fps == 1, "later keys are read behind a UTF-8 byte order mark");

	/* The buffer from config_read_file() is NUL-terminated even when the file
	 * ends in the last digit of a value with no newline. With a buffer that
	 * holds exactly the file's bytes, AddressSanitizer reports a read past
	 * the end here. */
	static const char text[] = "show_cpu = 0\nshow_fps = 1";
	FILE *f = tmpfile();
	char *buf;

	fwrite(text, 1, sizeof(text) - 1, f);
	buf = config_read_file(f);
	fclose(f);
	CHECK(buf != NULL && strlen(buf) == sizeof(text) - 1, "file buffer holds the file and a terminating NUL");
	show_fps = 0;
	if (buf)
		config_read(buf);
	CHECK(show_fps == 1, "value in the last byte of a file without newline is read");
	free(buf);

	f = tmpfile();
	buf = config_read_file(f);
	fclose(f);
	CHECK(buf != NULL && buf[0] == 0, "empty file gives an empty string");
	free(buf);

	printf("%s\n", failures ? "FAILED" : "PASSED");
	return failures ? 1 : 0;
}
