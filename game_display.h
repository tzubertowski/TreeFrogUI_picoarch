#ifndef GAME_DISPLAY_H
#define GAME_DISPLAY_H

#include <stddef.h>
#include "scale.h"

void game_display_init(void *driver, int direct_scanout);
void game_display_restore_launcher(int pw, int ph);
int game_display_present(const void *src, int w, int h, int pitch,
                         enum scale_size mode, double aspect, int pw, int ph);
int game_display_present_ui(const void *src, int w, int h, int pitch, int pw, int ph);
void game_display_leave(void);

#endif
