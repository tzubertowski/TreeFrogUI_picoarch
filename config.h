#ifndef CONFIG_H
#define CONFIG_H

#include <stdio.h>
#include <stddef.h>
#include <stdint.h>

void config_write(FILE *f);
void config_read(const char *cfg);
size_t config_generic_count(void);
int config_generic_index(const char *name);
void config_generic_get(uint32_t *out);
void config_generic_set(const uint32_t *in);
void config_read_generic(const char *cfg);
void config_write_sparse(FILE *f, const uint32_t *baseline, const char *existing);
/* In-game hotkeys (SF3500): physical button chords, layered like every other key
 * (global.cfg -> system -> game).  Value = "BTN+BTN", "none", or absent = built-in default. */
enum { HK_MENU, HK_SAVE_STATE, HK_LOAD_STATE, HK_FAST_FORWARD, HK_REWIND, HK_N };
#define HK_LEN 32
extern uint32_t hotkey_mask[HK_N];          /* resolved raw-button masks used by the input code; 0 = disabled */
const char *config_hotkey_key(int i);       /* "hotkey_menu", ... */
void hotkeys_clear(void);                   /* forget every configured value (back to defaults) */
void hotkeys_resolve(void);                 /* turn the configured strings into hotkey_mask[] */
int hotkey_parse(const char *s, uint32_t *mask);   /* 1 = ok (mask 0 for "none"), 0 = invalid */
void config_hotkey_baseline_read(const char *cfg);
void config_hotkey_baseline_clear(void);
int config_has_key(const char *cfg, const char *key);   /* 1 if "key = " starts a line in cfg */

#endif
