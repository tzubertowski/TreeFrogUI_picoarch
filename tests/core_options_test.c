#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "options.h"
#include "libpicofe/menu.h"
#include "libpicofe/input.h"

#define PA_ERROR(...) fprintf(stderr, __VA_ARGS__)
struct core_options core_options;
static int actions[64], used, length, expected_rows, expected_first;
static unsigned ticks;
static struct core_option_entry fixture[40];

static struct core_option_entry *options_get_fixture(const char *key)
{
	for (size_t i = 0; i < core_options.len; i++)
		if (!strcmp(fixture[i].key, key)) return &fixture[i];
	return NULL;
}
struct core_option_entry *options_get_entry(const char *key) { return options_get_fixture(key); }
int *options_get_value_ptr(const char *key) { return &options_get_entry(key)->value; }
const char **options_get_options(const char *key) { return (const char **)options_get_entry(key)->labels; }
void options_update_changed(void) {}
static int save_config(int game) { return 0; }
static unsigned plat_get_ticks_ms(void) { return ticks; }
static void plat_sleep_ms(int ms) {}
void menu_selection_reset(void) {}
int menu_selection_animating(void) { return 0; }
static int me_count(const menu_entry *menu)
{
	int n = 0;
	while (menu[n].name) n++;
	return n;
}
static void me_draw(menu_entry *menu, int sel, void *more)
{
	int n = me_count(menu);
	assert(sel >= 0 && sel < n);
	if (used == 0) {
		assert(n == expected_rows);
		assert(menu[0].var == &fixture[expected_first].value);
	}
	for (int i = 0; i < n; i++)
		if (menu[i].beh == MB_OPT_ENUM)
			assert(((const char **)menu[i].data)[*(int *)menu[i].var]);
}
static int me_process(menu_entry *entry, int next, int lr)
{
	if (entry->beh != MB_OPT_ENUM) return 0;
	*(int *)entry->var = next;
	return 1;
}
static void (*idle)(void *);
static void *idle_data;
void in_menu_wait_set_idle_callback(void (*cb)(void *), void *data)
{
	idle = cb;
	idle_data = data;
}
int in_menu_wait_any(char *ch, int ms) { return 0; }
int in_menu_wait(int mask, char *ch, int ms)
{
	ticks += 500;
	assert(idle);
	idle(idle_data);
	assert(used < length);
	return actions[used++];
}
#include "pagination.inc"

static void run(int rows, const int *keys, size_t count)
{
	used = 0;
	length = count;
	expected_rows = rows;
	if (count) memcpy(actions, keys, count * sizeof(*keys));
	menu_loop_core_options(0, 0);
	assert(used == length && !idle);
}
#define RUN(rows, ...) run(rows, (int[]){__VA_ARGS__}, sizeof((int[]){__VA_ARGS__}) / sizeof(int))

int main(void)
{
	char *labels[] = {"Disabled", "A long enabled value", NULL};
	char keys[40][16];
	for (int n = 0; n < 40; n++) {
		snprintf(keys[n], sizeof(keys[n]), "option%d", n);
		fixture[n].key = keys[n];
		fixture[n].desc = "A deliberately long option name";
		fixture[n].labels = labels;
		fixture[n].visible = true;
	}
	core_options.entries = fixture;
	run(0, NULL, 0);
	core_options.len = 1;
	fixture[0].visible = false;
	run(0, NULL, 0);
	fixture[0].visible = true;
	RUN(1, PBTN_RIGHT, PBTN_MBACK);
	assert(fixture[0].value == 1);
	RUN(1, PBTN_LEFT, PBTN_MBACK);
	assert(fixture[0].value == 0);
	core_options.len = 12;
	fixture[11].visible = false;
	RUN(11, PBTN_MBACK);
	fixture[11].visible = true;
	/* Previous wraps to the last page, Next wraps to the first. */
	RUN(13, PBTN_UP, PBTN_MOK, PBTN_RIGHT, PBTN_DOWN, PBTN_MOK, PBTN_MBACK);
	assert(fixture[11].value == 1);
	core_options.len = 26;
	fixture[0].blocked = true;
	expected_first = 1;
	/* Three pages with 11, 11 and 3 visible rows. */
	RUN(13, PBTN_UP, PBTN_MOK, PBTN_RIGHT, PBTN_UP, PBTN_MOK,
	    PBTN_RIGHT, PBTN_UP, PBTN_MOK, PBTN_LEFT, PBTN_MBACK);
	assert(fixture[23].value == 1 && fixture[12].value == 1 && fixture[1].value == 0);
	RUN(13, PBTN_MBACK);
	puts("Core options pagination passed");
}
