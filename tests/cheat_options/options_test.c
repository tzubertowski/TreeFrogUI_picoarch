/* Host test for the libretro core option tables (options.c).
 *
 * options.c is included directly. Each case runs in its own process, so a
 * crash in one case is reported as a failure of that case and does not hide
 * the others.
 *
 * Info strings stay NULL or short on purpose: wrapping goes through
 * string_wrap(), which is outside the scope of this test.
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "libretro.h"

void core_log_cb(enum retro_log_level level, const char *fmt, ...) {
	(void)level;
	(void)fmt;
}

#include "../../options.c"

const struct core_override *get_overrides(void) {
	return NULL;
}

static int failures;

#define CHECK(cond, msg) do { \
	if (!(cond)) { \
		printf("  check failed: %s (%s:%d)\n", msg, __FILE__, __LINE__); \
		failures++; \
	} \
} while (0)

static void case_v1_valid(void) {
	static const struct retro_core_option_definition defs[] = {
		{ "test_speed", "Speed", NULL,
		  { { "slow", NULL }, { "fast", "Fast!" }, { NULL, NULL } }, "fast" },
		{ NULL, NULL, NULL, { { NULL, NULL } }, NULL }
	};
	const char **labels;

	options_init(defs);
	CHECK(core_options.len == 1, "one entry");
	CHECK(!strcmp(core_options.entries[0].desc, "Speed"), "desc kept");
	CHECK(!strcmp(options_get_value("test_speed"), "fast"), "default value used");
	labels = options_get_options("test_speed");
	CHECK(labels && !strcmp(labels[0], "slow") && !strcmp(labels[1], "Fast!") && !labels[2], "labels");
	options_free();
}

/* libretro.h describes desc as the menu label but nothing forces a core to
 * set it. The key is the only label left. */
static void case_v1_null_desc(void) {
	static const struct retro_core_option_definition defs[] = {
		{ "test_option", NULL, NULL,
		  { { "a", NULL }, { "b", NULL }, { NULL, NULL } }, "b" },
		{ NULL, NULL, NULL, { { NULL, NULL } }, NULL }
	};

	options_init(defs);
	CHECK(core_options.len == 1, "one entry");
	CHECK(core_options.entries[0].desc != NULL, "desc is set");
	if (core_options.entries[0].desc)
		CHECK(!strcmp(core_options.entries[0].desc, "test_option"), "desc falls back to the key");
	CHECK(!strcmp(options_get_value("test_option"), "b"), "default value used");
	options_free();
}

static void case_var_valid(void) {
	static const struct retro_variable vars[] = {
		{ "test_skip", "Frameskip; disabled|auto|threshold" },
		{ NULL, NULL }
	};
	const char **labels;

	options_init_variables(vars);
	CHECK(core_options.len == 1, "one entry");
	CHECK(!strcmp(core_options.entries[0].desc, "Frameskip"), "desc split off");
	labels = options_get_options("test_skip");
	CHECK(labels && !strcmp(labels[0], "disabled") && !strcmp(labels[1], "auto")
		&& !strcmp(labels[2], "threshold") && !labels[3], "three values");
	options_set_value("test_skip", "auto");
	CHECK(!strcmp(options_get_value("test_skip"), "auto"), "value can be set");
	options_free();
}

/* A variable string with no ';' at all. The entry still needs a label,
 * because menu.c uses desc as the row name and a NULL name ends the page. */
static void case_var_no_separator(void) {
	static const struct retro_variable vars[] = {
		{ "test_plain", "on|off" },
		{ NULL, NULL }
	};
	const char **labels;

	options_init_variables(vars);
	CHECK(core_options.len == 1, "one entry");
	CHECK(core_options.entries[0].desc != NULL, "desc is set");
	if (core_options.entries[0].desc)
		CHECK(!strcmp(core_options.entries[0].desc, "test_plain"), "desc falls back to the key");
	labels = options_get_options("test_plain");
	CHECK(labels && !strcmp(labels[0], "on") && !strcmp(labels[1], "off") && !labels[2], "values kept");
	options_free();
}

/* A ';' that is not followed by a space is not the description separator. */
static void case_var_semicolon_without_space(void) {
	static const struct retro_variable vars[] = {
		{ "test_semi", "Mode;on|off" },
		{ NULL, NULL }
	};

	options_init_variables(vars);
	CHECK(core_options.len == 1, "one entry");
	CHECK(core_options.entries[0].desc != NULL, "desc is set");
	CHECK(options_get_value("test_semi") != NULL, "a value is selected");
	options_free();
}

static void case_var_null_value(void) {
	static const struct retro_variable vars[] = {
		{ "test_null", NULL },
		{ NULL, NULL }
	};

	options_init_variables(vars);
	CHECK(core_options.len == 1, "one entry");
	CHECK(core_options.entries[0].desc != NULL, "desc is set");
	CHECK(options_get_value("test_null") != NULL, "a value is selected");
	options_free();
}

struct test_case {
	const char *name;
	void (*fn)(void);
};

static const struct test_case cases[] = {
	{ "v1 valid definition", case_v1_valid },
	{ "v1 definition without desc", case_v1_null_desc },
	{ "variable valid", case_var_valid },
	{ "variable without ';'", case_var_no_separator },
	{ "variable with ';' but no space", case_var_semicolon_without_space },
	{ "variable with NULL value", case_var_null_value },
};

int main(void) {
	int bad = 0;

	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		int status;
		pid_t pid;

		fflush(stdout);
		pid = fork();
		if (pid < 0) {
			perror("fork");
			return 2;
		}
		if (pid == 0) {
			cases[i].fn();
			fflush(stdout);
			_exit(failures ? 1 : 0);
		}
		waitpid(pid, &status, 0);
		if (WIFEXITED(status) && WEXITSTATUS(status) == 0) {
			printf("ok   %s\n", cases[i].name);
		} else {
			if (WIFSIGNALED(status))
				printf("FAIL %s (signal %d)\n", cases[i].name, WTERMSIG(status));
			else
				printf("FAIL %s\n", cases[i].name);
			bad++;
		}
	}

	if (bad) {
		printf("%d case(s) failed\n", bad);
		return 1;
	}
	puts("options_test: all cases passed");
	return 0;
}
