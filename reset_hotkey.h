#ifndef __RESET_HOTKEY_H__
#define __RESET_HOTKEY_H__

#include "main.h"

/*
 * Press filter for the bindable "Reset Game" emulator action.
 *
 * Pure logic with no SDL, so tests/reset_hotkey can drive it on a host.
 * pa_input_poll() (core.c) calls reset_hotkey_poll() once per poll.
 *
 *   emu_actions  actions[IN_BINDTYPE_EMU] from in_update(): the bit of every
 *                emulator action whose bound key is down in this poll. Only
 *                the EACTION_RESET bit is read.
 *   blocked      a hotkey layer is active in this poll: SELECT or FN is down
 *                (every other hotkey starts with one of them, and the menu
 *                opens on SELECT+START or FN)
 *
 * Returns 1 exactly once per press, never every poll while the key is held.
 * A reset throws away the unsaved game, so the filter errs on not firing:
 *
 *  - The key must stay down for RESET_HOTKEY_CONFIRM_POLLS polls. If SELECT
 *    lands a frame or two after the bound key, as it does when SELECT+R2 is
 *    pressed "together", the press is blocked before it fires.
 *  - After a fire, or after any blocked poll, the key must be seen released
 *    for RESET_HOTKEY_REARM_POLLS polls before it can fire again. This also
 *    covers the menu: menu_loop() blocks, the key may go down or stay down
 *    inside it, and neither counts as a new press on return.
 *  - A zeroed struct is disarmed, so a key already down at start-up (or at
 *    game launch) does not reset anything.
 *
 * The count of 8 is the one the menu hotkey uses to re-arm after SELECT.
 */
#define RESET_HOTKEY_CONFIRM_POLLS 3
#define RESET_HOTKEY_REARM_POLLS   8

struct reset_hotkey {
	int armed;    /* a fresh press may fire */
	int held_cnt; /* consecutive unblocked polls with the key down */
	int off_cnt;  /* consecutive unblocked polls with the key up */
};

static inline int reset_hotkey_poll(struct reset_hotkey *s, int emu_actions, int blocked)
{
	int held = (emu_actions >> EACTION_RESET) & 1;

	if (blocked) {
		s->armed = 0;
		s->off_cnt = 0;
		return 0;
	}

	if (!held) {
		s->held_cnt = 0;
		if (!s->armed && ++s->off_cnt >= RESET_HOTKEY_REARM_POLLS)
			s->armed = 1;
		return 0;
	}

	s->off_cnt = 0;
	if (!s->armed || ++s->held_cnt < RESET_HOTKEY_CONFIRM_POLLS)
		return 0;

	s->armed = 0;
	s->held_cnt = 0;
	return 1;
}

#endif /* __RESET_HOTKEY_H__ */
