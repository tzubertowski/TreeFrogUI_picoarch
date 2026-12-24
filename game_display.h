#ifndef GAME_DISPLAY_H
#define GAME_DISPLAY_H

#include <stddef.h>
#include "scale.h"

void game_display_init(void *driver, int direct_scanout);
/* GE rotation of game frames; prescale: sharper, at more CPU cost. Both are
 * off and on by default, and a change applies from the next frame. */
void game_display_set_ge(int enabled, int prescale);
void game_display_restore_launcher(int pw, int ph);
int game_display_present(const void *src, int w, int h, int pitch,
                         enum scale_size mode, double aspect, int pw, int ph);
int game_display_present_ui(const void *src, int w, int h, int pitch, int pw, int ph);
void game_display_leave(void);

#endif
