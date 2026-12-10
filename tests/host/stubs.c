/* Link-time stand-ins for everything config.c needs from the rest of
 * picoarch, so the config reader can be built and tested on a host. */
#include <stdarg.h>
#include <string.h>

#include "main.h"
#include "options.h"

int show_fps, show_cpu, show_hud, limit_frames, enable_audio, ff_enabled;
int rewind_enabled, audio_mono, sf3000_sharpness, aspect_ratio_mode;
int optimize_text;
unsigned audio_buffer_size;
enum scale_size scale_size;
enum scale_filter scale_filter;
struct core_options core_options;

/* Records the last option set through config_read() so tests can inspect it. */
char stub_set_key[64];
char stub_set_value[64];

const char *options_get_value(const char *key) { (void)key; return ""; }

void options_set_value(const char *key, const char *value)
{
	strncpy(stub_set_key, key, sizeof(stub_set_key) - 1);
	strncpy(stub_set_value, value, sizeof(stub_set_value) - 1);
}

void core_log_cb(enum retro_log_level level, const char *fmt, ...)
{
	(void)level;
	(void)fmt;
}
