/*
 * Host and mipsel test for the bindable "Reset Game" hotkey. Build and run it
 * with tests/reset_hotkey/run.sh.
 *
 * It exercises the real reset_hotkey.h, the real main.h enum, the real
 * emuctrl_actions and me_ctrl_actions tables (cut out of menu.c by run.sh),
 * and the real libpicofe/input.c and libpicofe/config_file.c. Only the input
 * driver is a stand-in: it copies the update and clean_binds loops of
 * libpicofe/in_sdl.c, minus the SDL event queue.
 */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdarg.h>

#include "main.h"
#include "reset_hotkey.h"
#include "libpicofe/input.h"
#include "libpicofe/menu.h"
#include "libpicofe/config_file.h"

/* Tables cut out of the real menu.c by run.sh. */
me_bind_action me_ctrl_actions[] =
#include "me_ctrl_actions.inc"
me_bind_action emuctrl_actions[] =
#include "emuctrl_actions.inc"

static int failures;
#define CHECK(cond) do { \
	if (!(cond)) { \
		printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
		failures++; \
	} \
} while (0)
#define CHECK_INT(got, want) do { \
	long g_ = (long)(got), w_ = (long)(want); \
	if (g_ != w_) { \
		printf("FAIL %s:%d: %s = %ld, want %ld\n", __FILE__, __LINE__, #got, g_, w_); \
		failures++; \
	} \
} while (0)

/* libpicofe wants these from the platform. */
void lprintf(const char *fmt, ...) { (void)fmt; }
void plat_sleep_ms(int ms) { (void)ms; }
unsigned int plat_get_ticks_ms(void) { return 0; }
int plat_wait_event(int *fds_hnds, int count, int timeout_ms)
{
	(void)fds_hnds; (void)count; (void)timeout_ms;
	return -1;
}

/* ---- the enum is what config files store ----------------------------- */

_Static_assert(EACTION_NONE == 0, "EACTION_NONE moved");
_Static_assert(EACTION_MENU == 1, "EACTION_MENU moved");
_Static_assert(EACTION_TOGGLE_HUD == 2, "EACTION_TOGGLE_HUD moved");
_Static_assert(EACTION_TOGGLE_FF == 3, "EACTION_TOGGLE_FF moved");
_Static_assert(EACTION_SAVE_STATE == 4, "EACTION_SAVE_STATE moved");
_Static_assert(EACTION_LOAD_STATE == 5, "EACTION_LOAD_STATE moved");
_Static_assert(EACTION_SCREENSHOT == 6, "EACTION_SCREENSHOT moved");
_Static_assert(EACTION_QUIT == 7, "EACTION_QUIT moved");
_Static_assert(EACTION_RESET == 8, "EACTION_RESET must be appended after EACTION_QUIT");
_Static_assert(EACTION_RESET < 31, "1 << EACTION_RESET must fit a signed int");

static const me_bind_action *find_emu_action(const char *config_name)
{
	for (int i = 0; emuctrl_actions[i].name != NULL; i++)
		if (emuctrl_actions[i].config_name &&
		    !strcmp(emuctrl_actions[i].config_name, config_name))
			return &emuctrl_actions[i];
	return NULL;
}

static void test_table(void)
{
	const me_bind_action *reset = find_emu_action("Reset Game");

	CHECK(reset != NULL);
	if (reset) {
		CHECK_INT(reset->mask, 1 << EACTION_RESET);
		/* config_write_keys copies at most 31 bytes of the name */
		CHECK(strlen(reset->config_name) < 31);
	}

	/* The four binds that already exist keep their stored values. */
	const me_bind_action *a;
	a = find_emu_action("Save State");
	CHECK(a && a->mask == (1 << 4));
	a = find_emu_action("Load State");
	CHECK(a && a->mask == (1 << 5));
	a = find_emu_action("Toggle FPS/CPU%");
	CHECK(a && a->mask == (1 << 2));
	a = find_emu_action("Toggle FF");
	CHECK(a && a->mask == (1 << 3));

	/* Every entry is one distinct bit below 31. */
	int seen = 0;
	for (int i = 0; emuctrl_actions[i].name != NULL; i++) {
		int m = emuctrl_actions[i].mask;
		CHECK(m > 0 && (m & (m - 1)) == 0);
		CHECK((seen & m) == 0);
		seen |= m;
	}

	/* parse_bind_val() matches by prefix of the config name; no config name
	 * may be a prefix of another, or one would shadow it on load. */
	for (int i = 0; emuctrl_actions[i].name != NULL; i++)
		for (int j = 0; emuctrl_actions[j].name != NULL; j++)
			if (i != j)
				CHECK(strncasecmp(emuctrl_actions[j].config_name,
				                  emuctrl_actions[i].config_name,
				                  strlen(emuctrl_actions[i].config_name)) != 0);
}

/* ---- the press filter ------------------------------------------------- */

#define RESET_BIT (1 << EACTION_RESET)

/*
 * A pattern is a list of polls, written as a character and an optional count:
 *   .  nothing down
 *   k  the bound key down
 *   S  SELECT down (a hotkey layer; also what the menu combo looks like here)
 *   B  the bound key and SELECT down
 *   o  every emulator bit except the reset bit down
 * ".8k12" is 8 idle polls, then 12 polls with the key down.
 */
struct run {
	int fires;
	int first_fire;  /* poll index of the first fire, or -1 */
	int polls;
};

static struct run feed(struct reset_hotkey *s, const char *pat)
{
	struct run r = { 0, -1, 0 };

	while (*pat) {
		char c = *pat++;
		int n = 0, have = 0, emu, blocked;

		while (*pat >= '0' && *pat <= '9') {
			n = n * 10 + (*pat++ - '0');
			have = 1;
		}
		if (!have)
			n = 1;

		emu = 0;
		blocked = 0;
		switch (c) {
		case '.': break;
		case 'k': emu = RESET_BIT; break;
		case 'S': blocked = 1; break;
		case 'B': emu = RESET_BIT; blocked = 1; break;
		case 'o': emu = ~RESET_BIT; break;
		default: assert(!"bad pattern");
		}

		while (n--) {
			if (reset_hotkey_poll(s, emu, blocked)) {
				if (r.first_fire < 0)
					r.first_fire = r.polls;
				r.fires++;
			}
			r.polls++;
		}
	}
	return r;
}

static int fires(struct reset_hotkey *s, const char *pat)
{
	return feed(s, pat).fires;
}

static void test_filter(void)
{
	struct reset_hotkey s;
	struct run r;

	/* held key fires once, on the CONFIRM-th poll, not every poll */
	memset(&s, 0, sizeof(s));
	r = feed(&s, ".8k200");
	CHECK_INT(r.fires, 1);
	CHECK_INT(r.first_fire, RESET_HOTKEY_REARM_POLLS + RESET_HOTKEY_CONFIRM_POLLS - 1);

	/* release, then press: fires again */
	memset(&s, 0, sizeof(s));
	CHECK_INT(fires(&s, ".8k20.8k20.8k20"), 3);

	/* a release shorter than the re-arm window is a bounce, not a press */
	memset(&s, 0, sizeof(s));
	CHECK_INT(fires(&s, ".8k20.7k20"), 1);
	CHECK_INT(fires(&s, ".8k20"), 1);

	/* a key already down at start-up does not fire; the next press does */
	memset(&s, 0, sizeof(s));
	CHECK_INT(fires(&s, "k50"), 0);
	CHECK_INT(fires(&s, ".8k50"), 1);

	/* a tap shorter than CONFIRM never fires and leaves the key armed */
	memset(&s, 0, sizeof(s));
	CHECK_INT(fires(&s, ".8k2.1k2.1"), 0);
	CHECK_INT(fires(&s, "k20"), 1);

	/* other emulator bits down do not count */
	memset(&s, 0, sizeof(s));
	CHECK_INT(fires(&s, ".8o50.8o50"), 0);

	/* the other bits down together with the reset bit still fire it once */
	memset(&s, 0, sizeof(s));
	{
		int all = ~0, n = 0;
		for (int i = 0; i < 8; i++)
			reset_hotkey_poll(&s, 0, 0);
		for (int i = 0; i < 50; i++)
			n += reset_hotkey_poll(&s, all, 0);
		CHECK_INT(n, 1);
	}

	/* SELECT (or FN, or the menu combo) held with the key: no fire, and no
	 * fire when SELECT lets go first with the key still down */
	memset(&s, 0, sizeof(s));
	CHECK_INT(fires(&s, ".8B20"), 0);
	CHECK_INT(fires(&s, "k20"), 0);
	CHECK_INT(fires(&s, ".8k20"), 1);

	/* SELECT down, key pressed later, SELECT released first */
	memset(&s, 0, sizeof(s));
	CHECK_INT(fires(&s, ".8S5B5k20"), 0);

	/* SELECT lands within the confirm window after the key ("together") */
	for (int lag = 0; lag < RESET_HOTKEY_CONFIRM_POLLS; lag++) {
		char pat[64];
		memset(&s, 0, sizeof(s));
		snprintf(pat, sizeof(pat), ".8k%dB20", lag);
		CHECK_INT(fires(&s, pat), 0);
	}
	/* ... and after it, the press was already a deliberate one */
	memset(&s, 0, sizeof(s));
	CHECK_INT(fires(&s, ".8k3B20"), 1);

	/* menu: the combo poll blocks; the key still down on return is no press */
	memset(&s, 0, sizeof(s));
	CHECK_INT(fires(&s, ".8B1k30"), 0);
	/* key pressed inside the menu and held on return */
	memset(&s, 0, sizeof(s));
	CHECK_INT(fires(&s, ".8k1B1k30"), 0);
	/* released inside the menu: press after the re-arm window fires */
	memset(&s, 0, sizeof(s));
	CHECK_INT(fires(&s, ".8B1.8k20"), 1);
	/* ... and one inside the window does not */
	memset(&s, 0, sizeof(s));
	CHECK_INT(fires(&s, ".8B1.7k20"), 0);

	/* the poll that fired is not repeated if SELECT comes later */
	memset(&s, 0, sizeof(s));
	CHECK_INT(fires(&s, ".8k10S10k10"), 1);
}

/* Randomised check against the rules in reset_hotkey.h, stated as runs of
 * polls instead of counters: a fire needs the key down and nothing blocked for
 * CONFIRM polls in a row, and the key must have been up with nothing blocked
 * for REARM polls in a row since the last fire, the last blocked poll, or the
 * start. Both directions are checked: it never fires without that, and it
 * never stays silent when that holds. */
static void test_filter_invariants(void)
{
	struct reset_hotkey s = { 0 };
	unsigned seed = 12345;
	int key = 0, sel = 0;
	int up_run = 0, down_run = 0, rearmed = 0, total = 0;
	int failures_before = failures;

	for (long i = 0; i < 2000000; i++) {
		int fire, should_fire;

		/* hold each state for a while so that long runs actually occur */
		seed = seed * 1103515245u + 12345u;
		if (((seed >> 16) & 15) == 0) key = !key;
		if (((seed >> 20) & 31) == 0) sel = !sel;

		should_fire = !sel && key && rearmed &&
			down_run + 1 >= RESET_HOTKEY_CONFIRM_POLLS;
		fire = reset_hotkey_poll(&s, key ? RESET_BIT : 0, sel);
		CHECK_INT(fire, should_fire);

		if (sel) {
			up_run = down_run = 0;
			rearmed = 0;
		} else if (key) {
			down_run++;
			up_run = 0;
		} else {
			down_run = 0;
			if (++up_run >= RESET_HOTKEY_REARM_POLLS)
				rearmed = 1;
		}
		if (fire) {
			rearmed = 0;
			down_run = 0;
			total++;
		}
		if (failures != failures_before)
			break;
	}
	CHECK(total > 1000);
}

/* ---- config round trip through the real libpicofe --------------------- */

enum { KEY_NONE, KEY_ESC, KEY_A, KEY_R, KEY_L2, KEY_R2, KEY_SELECT, KEY_X, KEY_COUNT };
static const char * const key_names[KEY_COUNT] = {
	[KEY_ESC]    = "MENU",
	[KEY_A]      = "A",
	[KEY_R]      = "R",
	[KEY_L2]     = "MENU+L",   /* sic: plat_sf3000.c labels L2/R2 this way */
	[KEY_R2]     = "MENU+R",
	[KEY_SELECT] = "SELECT",
	[KEY_X]      = "X",
};
static int key_down[KEY_COUNT];

static void fake_probe(const in_drv_t *drv)
{
	(void)drv;
	in_register("sdl:keys", -1, NULL, KEY_COUNT, key_names, 0);
}
static void fake_free(void *d) { (void)d; }
static const char * const *fake_get_key_names(const in_drv_t *drv, int *count)
{
	(void)drv;
	*count = KEY_COUNT;
	return key_names;
}
/* same loop as in_sdl_update() */
static int fake_update(void *d, const int *binds, int *result)
{
	(void)d;
	for (int sym = 0; sym < KEY_COUNT; sym++) {
		if (!key_down[sym])
			continue;
		for (int b = 0; b < IN_BINDTYPE_COUNT; b++)
			result[b] |= binds[IN_BIND_OFFS(sym, b)];
	}
	return 0;
}
static int fake_update_keycode(void *d, int *is_down) { (void)d; (void)is_down; return -1; }
static int fake_menu_translate(void *d, int kc, char *ch) { (void)d; (void)kc; (void)ch; return 0; }
/* same as in_sdl_clean_binds() minus the emu_keys bookkeeping */
static int fake_clean_binds(void *d, int *binds, int *def_binds)
{
	int n = 0;
	(void)d; (void)def_binds;
	for (int t = 0; t < IN_BINDTYPE_COUNT; t++)
		for (int i = 0; i < KEY_COUNT; i++)
			if (binds[IN_BIND_OFFS(i, t)])
				n++;
	return n;
}
static int fake_get_key_code(const char *name) { (void)name; return -1; }

static const in_drv_t fake_drv = {
	.prefix         = "sdl:",
	.probe          = fake_probe,
	.free           = fake_free,
	.get_key_names  = fake_get_key_names,
	.update         = fake_update,
	.update_keycode = fake_update_keycode,
	.menu_translate = fake_menu_translate,
	.clean_binds    = fake_clean_binds,
	.get_key_code   = fake_get_key_code,
};

/* what plat_sf3000.c ships: ESCAPE opens the menu, and nothing else is an
 * emulator bind */
static const struct in_default_bind fake_defbinds[] = {
	{ KEY_ESC, IN_BINDTYPE_EMU, EACTION_MENU },
	{ 0, 0, 0 }
};
static const struct in_pdata fake_pdata = { .defbinds = fake_defbinds, .key_names = key_names };

static char *dump_config(void)
{
	FILE *f = tmpfile();
	long n;
	char *buf;

	assert(f);
	config_write_keys(f);
	n = ftell(f);
	rewind(f);
	buf = calloc(1, n + 1);
	assert(buf && fread(buf, 1, n, f) == (size_t)n);
	fclose(f);
	return buf;
}

static void clear_keys(void) { memset(key_down, 0, sizeof(key_down)); }

static int emu_word(void)
{
	int actions[IN_BINDTYPE_COUNT] = { 0 };
	in_update(actions);
	return actions[IN_BINDTYPE_EMU];
}

static void test_config_round_trip(void)
{
	const int mask_reset = 1 << EACTION_RESET;
	const int *binds;
	char *cfg;

	in_register_driver(&fake_drv, fake_defbinds, &fake_pdata);
	in_probe();
	binds = in_get_dev_binds(0);
	CHECK(binds != NULL);
	if (!binds)
		return;

	/* what the Controls menu does when the user presses R for "Reset Game":
	 * in_bind_key(dev, key, mask, IN_BINDTYPE_EMU, 0). Next to it: another
	 * emulator bind, a player bind on the same key, and the default menu bind. */
	CHECK_INT(in_bind_key(0, KEY_R, mask_reset, IN_BINDTYPE_EMU, 0), 0);
	CHECK_INT(in_bind_key(0, KEY_L2, 1 << EACTION_SAVE_STATE, IN_BINDTYPE_EMU, 0), 0);
	CHECK_INT(in_bind_key(0, KEY_R, 1 << RETRO_DEVICE_ID_JOYPAD_R, IN_BINDTYPE_PLAYER12, 0), 0);
	binds = in_get_dev_binds(0);
	CHECK_INT(binds[IN_BIND_OFFS(KEY_R, IN_BINDTYPE_EMU)], mask_reset);

	/* the word pa_input_poll() sees: only while that key is down */
	clear_keys();
	CHECK_INT(emu_word() & mask_reset, 0);
	key_down[KEY_R] = 1;
	CHECK_INT(emu_word() & mask_reset, mask_reset);
	CHECK_INT(emu_word() & ~mask_reset, 0);
	key_down[KEY_R] = 0;
	key_down[KEY_L2] = 1;     /* Save State's key: the reset bit stays clear */
	CHECK_INT(emu_word() & mask_reset, 0);
	key_down[KEY_L2] = 0;

	/* write, wipe, read back */
	cfg = dump_config();
	CHECK(strstr(cfg, "bind R = Reset Game\n") != NULL);
	CHECK(strstr(cfg, "bind MENU+L = Save State\n") != NULL);
	CHECK(strstr(cfg, "bind R = player1 R BUTTON\n") != NULL);

	in_unbind_all(0, -1, -1);
	binds = in_get_dev_binds(0);
	CHECK(binds == NULL || binds[IN_BIND_OFFS(KEY_R, IN_BINDTYPE_EMU)] == 0);

	config_read_keys(cfg);
	binds = in_get_dev_binds(0);
	CHECK(binds != NULL);
	if (binds) {
		CHECK_INT(binds[IN_BIND_OFFS(KEY_R, IN_BINDTYPE_EMU)], mask_reset);
		CHECK_INT(binds[IN_BIND_OFFS(KEY_L2, IN_BINDTYPE_EMU)], 1 << EACTION_SAVE_STATE);
		CHECK_INT(binds[IN_BIND_OFFS(KEY_R, IN_BINDTYPE_PLAYER12)], 1 << RETRO_DEVICE_ID_JOYPAD_R);
		/* a signed shift overflow would have set the sign bit */
		for (int k = 0; k < KEY_COUNT; k++)
			CHECK(binds[IN_BIND_OFFS(k, IN_BINDTYPE_EMU)] >= 0);
	}
	key_down[KEY_R] = 1;
	CHECK_INT(emu_word() & mask_reset, mask_reset);
	key_down[KEY_R] = 0;

	/* the file written again is byte for byte the same */
	{
		char *again = dump_config();
		CHECK(strcmp(cfg, again) == 0);
		free(again);
	}
	free(cfg);

	/* a config saved before this change, with no reset bind: nothing is bound
	 * to it, the other binds load as before */
	in_unbind_all(0, -1, -1);
	cfg = strdup("binddev = sdl:keys\n"
	             "bind MENU+L = Save State\n"
	             "bind MENU+R = Toggle FF\n");
	config_read_keys(cfg);
	free(cfg);
	binds = in_get_dev_binds(0);
	CHECK(binds != NULL);
	if (binds) {
		for (int k = 0; k < KEY_COUNT; k++)
			CHECK_INT(binds[IN_BIND_OFFS(k, IN_BINDTYPE_EMU)] & mask_reset, 0);
		CHECK_INT(binds[IN_BIND_OFFS(KEY_L2, IN_BINDTYPE_EMU)], 1 << EACTION_SAVE_STATE);
		CHECK_INT(binds[IN_BIND_OFFS(KEY_R2, IN_BINDTYPE_EMU)], 1 << EACTION_TOGGLE_FF);
	}
	for (int k = 1; k < KEY_COUNT; k++) {
		clear_keys();
		key_down[k] = 1;
		CHECK_INT(emu_word() & mask_reset, 0);
	}
	clear_keys();

	/* ... and a bind written by this build, "Reset Game", read by a build
	 * that does not know it, only logs; here we check the lookup is exact:
	 * "Reset" alone must not be taken for another action */
	in_unbind_all(0, -1, -1);
	cfg = strdup("binddev = sdl:keys\n"
	             "bind A = Reset Game\n"
	             "bind X = Toggle FPS/CPU%\n");
	config_read_keys(cfg);
	free(cfg);
	binds = in_get_dev_binds(0);
	CHECK(binds != NULL);
	if (binds) {
		CHECK_INT(binds[IN_BIND_OFFS(KEY_A, IN_BINDTYPE_EMU)], mask_reset);
		CHECK_INT(binds[IN_BIND_OFFS(KEY_X, IN_BINDTYPE_EMU)], 1 << EACTION_TOGGLE_HUD);
	}
}

/* ---- the chain, end to end -------------------------------------------- */

/* A bound key held down for a second, polled at 60 Hz through the real
 * in_update(), resets once. Menu combo and SELECT never reset. */
static void test_chain(void)
{
	struct reset_hotkey s = { 0 };
	int n = 0;

	clear_keys();
	for (int i = 0; i < 10; i++)
		reset_hotkey_poll(&s, emu_word(), 0);

	/* "Reset Game" is still bound to A from the config read above */
	key_down[KEY_A] = 1;
	for (int i = 0; i < 60; i++)
		n += reset_hotkey_poll(&s, emu_word(), key_down[KEY_SELECT]);
	CHECK_INT(n, 1);

	key_down[KEY_A] = 0;
	for (int i = 0; i < 20; i++)
		reset_hotkey_poll(&s, emu_word(), 0);

	n = 0;
	key_down[KEY_SELECT] = 1;
	key_down[KEY_A] = 1;
	for (int i = 0; i < 60; i++)
		n += reset_hotkey_poll(&s, emu_word(), key_down[KEY_SELECT]);
	CHECK_INT(n, 0);
	clear_keys();
}

int main(void)
{
	test_table();
	test_filter();
	test_filter_invariants();
	test_config_round_trip();
	test_chain();

	if (failures) {
		printf("%d check(s) failed\n", failures);
		return 1;
	}
	printf("reset_hotkey: all checks passed\n");
	return 0;
}
