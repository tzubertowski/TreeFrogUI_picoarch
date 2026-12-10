#include <stdlib.h>
#include <string.h>
#include "config.h"
#include "main.h"
#include "options.h"
#include "scale.h"
#include "util.h"

typedef enum {
	CE_TYPE_STR = 0,
	CE_TYPE_NUM = 4,
} config_entry_type;

#define CE_STR(val)	                                                  \
	{ #val, CE_TYPE_STRING, val }

#define CE_NUM(val)	                                                  \
	{ #val, CE_TYPE_NUM, &val }

static const struct {
	const char *name;
	config_entry_type type;
	void *val;
} config_data[] = {
	CE_NUM(show_fps),
	CE_NUM(show_cpu),
	CE_NUM(ff_enabled),
	CE_NUM(rewind_enabled),
	CE_NUM(audio_mono),
	CE_NUM(limit_frames),
	CE_NUM(audio_buffer_size),
	CE_NUM(scale_size),
	// CE_NUM(max_upscale),
	CE_NUM(scale_filter),
	CE_NUM(sf3000_sharpness),
	CE_NUM(aspect_ratio_mode),
	CE_NUM(optimize_text),
};

void config_write(FILE *f)
{
	for (size_t i = 0; i < array_size(config_data); i++) {
		switch (config_data[i].type)
		{
		case CE_TYPE_STR:
			fprintf(f, "%s = %s\n", config_data[i].name, (char *)config_data[i].val);
			break;
		case CE_TYPE_NUM:
			fprintf(f, "%s = %u\n", config_data[i].name, *(uint32_t *)config_data[i].val);
			break;
		default:
			PA_WARN("unhandled type %d for %s\n", config_data[i].type, (char *)config_data[i].val);
			break;
		}
	}

	for (size_t i = 0; i < core_options.len; i++) {
		struct core_option_entry *entry = &core_options.entries[i];
		if (!entry->blocked)
			fprintf(f, "%s = %s\n", entry->key, options_get_value(entry->key));
	}
}

static void parse_str_val(char *cval, const char *src)
{
	strncpy(cval, src, 256);
	cval[256 - 1] = 0;
	cval[strcspn(cval, "\r\n")] = 0;
}

/* Returns 1 when a number was read into *cval, 0 when src holds none. */
static int parse_num_val(uint32_t *cval, const char *src)
{
	char *tmp = NULL;
	uint32_t val;
	val = strtoul(src, &tmp, 10);
	if (tmp == NULL || src == tmp)
		return 0; // parse failed

	*cval = val;
	return 1;
}

/* Finds "<key> = " at the start of a line (blanks allowed before it) and
 * returns a pointer to the value. Matching only at a line start keeps a key
 * that is the tail of another one ("frameskip" in "gpsp_frameskip = 1")
 * from picking up the wrong line. */
static const char *config_find_value(const char* cfg, const char *key) {
	const char *tmp;
	size_t key_len = strlen(key);

	/* Editors on Windows may save the file with a UTF-8 BOM in front of the
	 * first line; it is not part of the first key. */
	if (strncmp(cfg, "\xEF\xBB\xBF", 3) == 0)
		cfg += 3;
	tmp = cfg;

	while ((tmp = strstr(tmp, key))) {
		const char *line = tmp;
		while (line > cfg && (line[-1] == ' ' || line[-1] == '\t'))
			line--;
		int at_line_start = (line == cfg || line[-1] == '\n' || line[-1] == '\r');

		tmp += key_len;
		if (at_line_start && strncmp(tmp, " = ", 3) == 0)
			return tmp + 3;
	}

	return NULL;
}

char *config_read_file(FILE *f)
{
	long end;
	size_t length;
	char *buf;

	fseek(f, 0, SEEK_END);
	end = ftell(f);
	fseek(f, 0, SEEK_SET);
	if (end < 0)
		return NULL;
	length = (size_t)end;

	/* One extra zeroed byte keeps the text NUL-terminated: the parser walks
	 * it with strstr()/strncmp(), which read past the end of a buffer that
	 * holds exactly the file's bytes. */
	buf = calloc(1, length + 1);
	if (!buf)
		return NULL;

	fread(buf, 1, length, f);
	return buf;
}

int config_scale_filter_loaded = 0;

int config_frogui_filter_applies(int config_override)
{
	return !config_override && !config_scale_filter_loaded;
}

void config_read(const char* cfg)
{
	config_scale_filter_loaded = 0;

	for (size_t i = 0; i < array_size(config_data); i++) {
		const char *tmp = config_find_value(cfg, config_data[i].name);
		if (!tmp)
			continue;

		if (config_data[i].type == CE_TYPE_STR) {
			parse_str_val(config_data[i].val, tmp);
			continue;
		}

		if (parse_num_val(config_data[i].val, tmp) &&
		    config_data[i].val == (void *)&scale_filter)
			config_scale_filter_loaded = 1;
	}

	for (size_t i = 0; i < core_options.len; i++) {
		char value[256] = {0};
		struct core_option_entry *entry = &core_options.entries[i];
		if (entry->blocked)
			continue;

		const char *tmp = config_find_value(cfg, entry->key);
		if (!tmp)
			continue;

		parse_str_val(value, tmp);
		options_set_value(entry->key, value);
	}
}
