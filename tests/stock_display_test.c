#include "../hwdisp.h"
#include <assert.h>
#include <dlfcn.h>
#include <stdint.h>
#include <string.h>

/* The shipped driver keeps an aspect default and a copy in its live painter. */
static struct {
    uint32_t reserved[4];
    uint32_t fullscreen;
} painter;
void *g_render = &painter;
int g_is_frogui;
static int default_fullscreen, aspect_calls, presents;

void dbg_log(const char *fmt, ...) { (void)fmt; }
int sf3000_is_r36sx(void) { return 1; }
int sf3000_is_gb350(void) { return 0; }
const char *sf3000_driver_path(void) { return "test-driver"; }
void sf3000_dump_fb_state(const char *stage) { (void)stage; }
void *__real_dlopen(const char *path, int flags);
void *__wrap_dlopen(const char *path, int flags)
{
    assert(!strcmp(path, "test-driver"));
    return __real_dlopen(NULL, flags);
}
int video_drivers_init(void) { return 1; }
void video_driver_deinit(void) { }
void fbdev_video_aspect_ratio(int fit) { default_fullscreen = !fit; ++aspect_calls; }
int video_driver_disp_frame(void *data, int w, int h, int pitch)
{
    assert(data && w == 2 && h == 2 && pitch == 4);
    assert(painter.fullscreen == (uint32_t)default_fullscreen);
    ++presents;
    return 0;
}

int main(void)
{
    uint16_t src[2][3] = {{1, 2, 0}, {3, 4, 0}};
    assert(hwdisp_init() == 0);
    for (int i = 0; i < 6; i++)
        hwdisp_present_game_stock(src, 2, 2, sizeof(src[0]), (i / 2) % 2);
    assert(aspect_calls == 3 && presents == 6);
    return 0;
}
