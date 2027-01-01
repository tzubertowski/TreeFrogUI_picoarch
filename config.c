#include <stdlib.h>
#include <string.h>
#include "config.h"
#include "main.h"
#include "options.h"
#include "scale.h"
#include "util.h"
#include <ctype.h>
#include <strings.h>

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
	CE_NUM(ge_games),
	CE_NUM(ge_prescale),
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

static void parse_num_val(uint32_t *cval, const char *src);
static const char *config_find_value(const char* cfg, const char *key);
int config_has_key(const char *cfg, const char *key);
/* ---- In-game hotkeys ---------------------------------------------------------------------------
 * Physical (raw cubevol) bits, the same on every SF3500 whatever FrogUI's keymap.txt says. */
static const struct { const char *name; int bit; } hk_buttons[] = {
	{ "SELECT", 0 }, { "START", 3 }, { "UP", 4 }, { "RIGHT", 5 }, { "DOWN", 6 }, { "LEFT", 7 },
	{ "L2", 8 }, { "R2", 9 }, { "L1", 10 }, { "R1", 11 }, { "X", 12 }, { "A", 13 }, { "B", 14 },
	{ "Y", 15 }, { "FN", 16 },
};
static const char *const hk_keys[HK_N] = {
	"hotkey_menu", "hotkey_save_state", "hotkey_load_state", "hotkey_fast_forward", "hotkey_rewind",
};
/* Defaults = what was hard-coded before: SELECT+START, SELECT+R2, SELECT+L2, SELECT+R1, SELECT+B. */
static const uint32_t hk_default[HK_N] = {
	(1u << 0) | (1u << 3), (1u << 0) | (1u << 9), (1u << 0) | (1u << 8),
	(1u << 0) | (1u << 11), (1u << 0) | (1u << 14),
};
static char hk_cfg[HK_N][HK_LEN];
uint32_t hotkey_mask[HK_N] = {
	(1u << 0) | (1u << 3), (1u << 0) | (1u << 9), (1u << 0) | (1u << 8),
	(1u << 0) | (1u << 11), (1u << 0) | (1u << 14),
};

const char *config_hotkey_key(int i) { return (i >= 0 && i < HK_N) ? hk_keys[i] : ""; }

static int hk_button_bit(const char *s, size_t n)
{
	for (size_t i = 0; i < sizeof(hk_buttons) / sizeof(hk_buttons[0]); i++)
		if (strlen(hk_buttons[i].name) == n && strncasecmp(hk_buttons[i].name, s, n) == 0)
			return hk_buttons[i].bit;
	return -1;
}

/* "SELECT+R2" -> mask; "none" -> 0.  A hotkey is a chord of exactly two different buttons: a single
 * button would fire during normal play. */
int hotkey_parse(const char *s, uint32_t *mask)
{
	size_t n = strcspn(s, "\r\n");
	const char *plus;
	int a, b;
	while (n && (*s == ' ' || *s == '\t')) { s++; n--; }
	while (n && (s[n - 1] == ' ' || s[n - 1] == '\t')) n--;
	if (n == 4 && strncasecmp(s, "none", 4) == 0) { *mask = 0; return 1; }
	plus = memchr(s, '+', n);
	if (!plus) return 0;
	a = hk_button_bit(s, (size_t)(plus - s));
	b = hk_button_bit(plus + 1, n - (size_t)(plus - s) - 1);
	if (a < 0 || b < 0 || a == b) return 0;
	*mask = (1u << a) | (1u << b);
	return 1;
}

void hotkeys_clear(void) { memset(hk_cfg, 0, sizeof hk_cfg); }

static void hotkeys_read_from(const char *cfg, char dst[][HK_LEN])
{
	for (int i = 0; i < HK_N; i++) {
		const char *v = config_find_value(cfg, hk_keys[i]);
		size_t n;
		if (!v) continue;
		n = strcspn(v, "\r\n");
		if (n >= HK_LEN) n = HK_LEN - 1;
		memcpy(dst[i], v, n);
		dst[i][n] = '\0';
	}
}

void hotkeys_resolve(void)
{
	for (int i = 0; i < HK_N; i++) {
		uint32_t m;
		hotkey_mask[i] = hk_default[i];
		if (hk_cfg[i][0] && hotkey_parse(hk_cfg[i], &m))
			hotkey_mask[i] = m;
	}
	/* The menu can never be switched off: it is the way back out of everything. */
	if (!hotkey_mask[HK_MENU])
		hotkey_mask[HK_MENU] = hk_default[HK_MENU];
}

/* ---- generic (non core-option) keys: access for the sparse "Save config" writer ---- */
size_t config_generic_count(void) { return array_size(config_data); }

int config_generic_index(const char *name)
{
	for (size_t i = 0; i < array_size(config_data); i++)
		if (strcmp(config_data[i].name, name) == 0)
			return (int)i;
	return -1;
}

void config_generic_get(uint32_t *out)
{
	for (size_t i = 0; i < array_size(config_data); i++)
		out[i] = config_data[i].type == CE_TYPE_NUM ? *(uint32_t *)config_data[i].val : 0;
}

void config_generic_set(const uint32_t *in)
{
	for (size_t i = 0; i < array_size(config_data); i++)
		if (config_data[i].type == CE_TYPE_NUM)
			*(uint32_t *)config_data[i].val = in[i];
}

/* Sparse "Save config": a generic key is written only when its value differs from `baseline` (what
 * the layers below this file would give) or when the file being replaced already has it, so saving
 * never pins a value that was merely inherited and never silently un-pins an existing one.  Core
 * options are always written in full: they belong to the core, not to the baseline. */
static char hk_base[HK_N][HK_LEN];
void config_write_sparse(FILE *f, const uint32_t *baseline, const char *existing)
{
	for (size_t i = 0; i < array_size(config_data); i++) {
		if (config_data[i].type != CE_TYPE_NUM)
			continue;
		uint32_t v = *(uint32_t *)config_data[i].val;
		if (v != baseline[i] || config_has_key(existing, config_data[i].name))
			fprintf(f, "%s = %u\n", config_data[i].name, v);
	}

	for (int i = 0; i < HK_N; i++)
		if (hk_cfg[i][0] && (strcmp(hk_cfg[i], hk_base[i]) != 0 || config_has_key(existing, hk_keys[i])))
			fprintf(f, "%s = %s\n", hk_keys[i], hk_cfg[i]);

	for (size_t i = 0; i < core_options.len; i++) {
		struct core_option_entry *entry = &core_options.entries[i];
		if (!entry->blocked)
			fprintf(f, "%s = %s\n", entry->key, options_get_value(entry->key));
	}
}

/* Hotkey baseline for the sparse save: same layering as config_baseline(), strings only. */
void config_hotkey_baseline_read(const char *cfg) { hotkeys_read_from(cfg, hk_base); }
void config_hotkey_baseline_clear(void) { memset(hk_base, 0, sizeof hk_base); }

/* Generic keys only (no core options): used to compute the baseline without touching the core. */
void config_read_generic(const char *cfg)
{
	for (size_t i = 0; i < array_size(config_data); i++) {
		const char *tmp = config_find_value(cfg, config_data[i].name);
		if (tmp && config_data[i].type == CE_TYPE_NUM)
			parse_num_val(config_data[i].val, tmp);
	}
}

static void parse_str_val(char *cval, const char *src)
{
	char *tmp;
	strncpy(cval, src, 256);
	cval[256 - 1] = 0;
	tmp = strchr(cval, '\n');
	if (tmp == NULL)
		tmp = strchr(cval, '\r');
	if (tmp != NULL)
		*tmp = 0;
}

static void parse_num_val(uint32_t *cval, const char *src)
{
	char *tmp = NULL;
	uint32_t val;
	val = strtoul(src, &tmp, 10);
	if (tmp == NULL || src == tmp)
		return; // parse failed

	*cval = val;
}

static const char *config_find_value(const char* cfg, const char *key);

/* Find "key = " at the START of a line and return a pointer to its value.  The old bare strstr()
 * also matched a key inside a longer name (scale_size inside max_scale_size), which would let a
 * value from one key leak into another; that matters once several config files are layered. */
static const char *config_find_value(const char* cfg, const char *key) {
	const char *tmp = cfg;
	size_t klen = strlen(key);

	while ((tmp = strstr(tmp, key))) {
		int at_line_start = (tmp == cfg) || tmp[-1] == '\n';
		tmp += klen;
		if (at_line_start && strncmp(tmp, " = ", 3) == 0)
			break;
	};

	if (tmp == NULL)
		return NULL;

	tmp += 3;
	return tmp;
}

int config_has_key(const char *cfg, const char *key)
{
	return cfg && config_find_value(cfg, key) != NULL;
}

void config_read(const char* cfg)
{
	hotkeys_read_from(cfg, hk_cfg);

	for (size_t i = 0; i < array_size(config_data); i++) {
		const char *tmp = config_find_value(cfg, config_data[i].name);
		if (!tmp)
			continue;

		if (config_data[i].type == CE_TYPE_STR) {
			parse_str_val(config_data[i].val, tmp);
			continue;
		}

		parse_num_val(config_data[i].val, tmp);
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
