#ifndef FROGUI_SETTINGS_H
#define FROGUI_SETTINGS_H

/* Single parser for FrogUI's /mnt/sdcard/frogui/settings.txt inside
 * picoarch (review: the file used to be parsed in three separate places -
 * main.c, plat_sdl.c and menu.c - and those copies could drift as soon
 * as the settings format changes).
 *
 * FORMAT CONTRACT (must match FrogUI's settings_save_file):
 *   - one "key=value" pair per line, '\n' terminated, optional '\r';
 *   - keys are case-sensitive; values are trimmed of trailing newline;
 *   - a missing file or a missing key means "absent" (default applies).
 * Adding a new consumer of a FrogUI setting goes through HERE, never
 * through another fopen/strncmp of the file. */

/* Returns 1 when the key exists and its value equals `val` exactly,
 * 0 when the key is absent or differs. */
int frogui_setting_is(const char *key, const char *val);
int frogui_setting_on(const char *key, int default_on);

/* Returns the integer value of `key` (atoi semantics), or `def` when the
 * key is absent or the file is missing. */
int frogui_setting_int(const char *key, int def);

/* Battery percentage 0-100 (-1 if unreadable) from cubevol's ADC nodes; sets
 * *charging to 1 while on charge. Cached ~5s. Defined in libpicofe/menu.c. */
int picoarch_battery_pct(int *charging);

/* TEST HOOK (only active when built with -DTF_FAKE_BATTERY): if /mnt/sdcard/frogui/battery_fake.txt exists and holds "<pct> [charging]"
 * (e.g. "12" or "12 1"), report that instead of the real battery. Returns 1 when active. */
int tf_fake_battery(int *pct, int *charging);

#endif
