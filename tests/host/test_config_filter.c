/* Host-side test for config.c: runs on any machine with a C compiler, no
 * SF3000 toolchain or device needed. Build and run with tests/host/run.sh. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "config.h"
#include "main.h"
#include "options.h"

/* ---- stubs for everything config.c links against ---- */
int show_fps, show_cpu, show_hud, limit_frames, enable_audio, ff_enabled;
int rewind_enabled, audio_mono, sf3000_sharpness, aspect_ratio_mode;
int optimize_text;
unsigned audio_buffer_size;
enum scale_size scale_size;
enum scale_filter scale_filter;
struct core_options core_options;

const char *options_get_value(const char *key) { (void)key; return ""; }
void options_set_value(const char *key, const char *value) { (void)key; (void)value; }
void core_log_cb(enum retro_log_level level, const char *fmt, ...) { (void)level; (void)fmt; }

static int failures;

#define CHECK(cond, msg) do { \
	if (!(cond)) { printf("FAIL: %s\n", msg); failures++; } \
	else printf("ok:   %s\n", msg); \
} while (0)

int main(void)
{
	/* No config file at all: main.c never calls config_read(). */
	CHECK(config_frogui_filter_applies(0) == 1, "no config: FrogUI's filter applies");

	scale_filter = SCALE_FILTER_BILINEAR;
	config_read("show_fps = 1\nscale_filter = 2\naspect_ratio_mode = 1\n");
	CHECK(scale_filter == SCALE_FILTER_SHARP, "saved Sharp filter is read back");
	CHECK(config_scale_filter_loaded == 1, "config with scale_filter reports it as loaded");
	CHECK(config_frogui_filter_applies(0) == 0, "saved filter: FrogUI's filter does not apply");

	scale_filter = SCALE_FILTER_BILINEAR;
	config_read("show_fps = 1\naspect_ratio_mode = 1\n");
	CHECK(scale_filter == SCALE_FILTER_BILINEAR, "config without scale_filter leaves the filter alone");
	CHECK(config_scale_filter_loaded == 0, "config without scale_filter reports it as not loaded");
	CHECK(config_frogui_filter_applies(0) == 1, "config without a filter: FrogUI's filter applies");
	CHECK(config_frogui_filter_applies(1) == 0, "game config without a filter: FrogUI's filter does not apply");

	/* A value that does not parse is not a saved choice: the default stays
	 * in charge and FrogUI's filter fills in. */
	scale_filter = SCALE_FILTER_NEAREST;
	config_read("show_fps = 1\nscale_filter = abc\n");
	CHECK(scale_filter == SCALE_FILTER_NEAREST, "unparsable scale_filter leaves the filter alone");
	CHECK(config_scale_filter_loaded == 0, "unparsable scale_filter is not reported as loaded");
	CHECK(config_frogui_filter_applies(0) == 1, "unparsable scale_filter: FrogUI's filter applies");
	config_read("scale_filter = \n");
	CHECK(config_frogui_filter_applies(0) == 1, "empty scale_filter: FrogUI's filter applies");

	config_read("scale_filter = 0\n");
	CHECK(config_scale_filter_loaded == 1, "loaded flag is set again by the next config");
	CHECK(config_frogui_filter_applies(1) == 0, "game config with a filter: FrogUI's filter does not apply");
	config_read("show_fps = 0\n");
	CHECK(config_scale_filter_loaded == 0, "loaded flag is cleared by a config without the key");

	printf("%s\n", failures ? "FAILED" : "PASSED");
	return failures ? 1 : 0;
}
