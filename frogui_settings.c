#include "frogui_settings.h"

#include <stdio.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

#define FROGUI_SETTINGS_FILE "/mnt/sdcard/frogui/settings.txt"

/* One shared pass over the file: find `key`, copy its raw value into
 * val_buf (newline/CR trimmed).  Returns 0 when found, -1 when absent. */
static int frogui_setting_lookup(const char *key, char *val_buf, int val_len)
{
	FILE *f = fopen(FROGUI_SETTINGS_FILE, "r");
	if (!f)
		return errno == ENOENT ? -1 : -2;
	char line[256];
	while (fgets(line, sizeof line, f)) {
		char *eq = strchr(line, '=');
		if (!eq)
			continue;
		*eq = '\0';
		if (strcmp(line, key) != 0)
			continue;
		char *val = eq + 1;
		char *nl = strchr(val, '\n'); if (nl) *nl = '\0';
		char *cr = strchr(val, '\r'); if (cr) *cr = '\0';
		snprintf(val_buf, val_len, "%s", val);
		fclose(f);
		return 0;
	}
	int failed = ferror(f);
	fclose(f);
	return failed ? -2 : -1;
}

int frogui_setting_on(const char *key, int default_on)
{
	char v[96];
	int result = frogui_setting_lookup(key, v, sizeof v);
	return result == -1 ? default_on : result == 0 && !strcmp(v, "on");
}

int frogui_setting_is(const char *key, const char *val)
{
	char v[96];
	if (frogui_setting_lookup(key, v, sizeof v) < 0)
		return 0;
	return strcmp(v, val) == 0;
}

int frogui_setting_int(const char *key, int def)
{
	char v[32];
	if (frogui_setting_lookup(key, v, sizeof v) < 0)
		return def;
	return atoi(v);
}

/* TEST HOOK, compiled out unless built with -DTF_FAKE_BATTERY: fake the battery level for testing the
 * low-battery warning and the charging look.  /mnt/sdcard/frogui/battery_fake.txt holds "<pct> [charging]";
 * it is re-read at every battery sample, so editing the file takes effect within ~5 s.  Normal builds
 * ignore the file (the function then reports "not faked"). */
int tf_fake_battery(int *pct, int *charging)
{
#ifdef TF_FAKE_BATTERY
	FILE *f = fopen("/mnt/sdcard/frogui/battery_fake.txt", "r");
	int p = -1, c = 0, n;
	if (!f) return 0;
	n = fscanf(f, "%d %d", &p, &c);
	fclose(f);
	if (n < 1 || p < 0 || p > 100) return 0;
	*pct = p;
	*charging = (n >= 2 && c) ? 1 : 0;
	return 1;
#else
	(void)pct; (void)charging;
	return 0;
#endif
}
