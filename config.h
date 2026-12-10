#ifndef CONFIG_H
#define CONFIG_H

#include <stdio.h>

/* Set by config_read() when the parsed config carried a scale_filter value
 * that parsed, so callers can tell a saved Filter choice from the built-in
 * default. */
extern int config_scale_filter_loaded;

/* True when FrogUI's Filter setting may replace the current one: this game
 * has no config of its own (config_override) and the config that was read
 * holds no saved Filter. */
int config_frogui_filter_applies(int config_override);

void config_write(FILE *f);
void config_read(const char *cfg);

#endif
