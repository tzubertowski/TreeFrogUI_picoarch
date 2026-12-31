/* Compile with game_display.c and the MIPS SDK. The fake controller records
 * ioctls and scanout pages, so checks do not require a physical framebuffer. */
#include "../game_display.h"
#include <assert.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <hcuapi/dis.h>
#include <hcuapi/fb.h>

static struct fb_var_screeninfo var;
static hcfb_scale_t scale_tuple;
static hcfb_lefttop_pos_t origin;
static struct dis_area visible;
static int hdmi;
static int rotated, views, pans, draws, locks, inits, reject_origin, reject_pan;
static size_t stride;
static uint8_t vram[4 * 1024 * 1024];
static uint16_t source[750][650];
static const void *drawn;
static int drawn_w, drawn_h, drawn_pitch;

void dbg_log(const char *fmt, ...) { (void)fmt; }
void video_driver_mutex_lock(void) { assert(!locks++); }
void video_driver_mutex_unlock(void) { assert(!--locks); }
void fbdev_video_aspect_ratio(int fit) { assert(locks && (fit == 0 || fit == 1)); }
void fbdev_deinit(void) { assert(locks); }
int fbdev_init(int w, int h, int color)
{
    assert(locks && color == 1);
    var.xres = w;
    var.yres = h;
    /* A successful stock reinit can leave the game scale and position active. */
    ++inits;
    return 0;
}
void fbdev_draw_frame(const void *src, int x, int y, int w, int h, int pitch)
{
    assert(locks && !x && !y && w <= (int)var.xres && h <= (int)var.yres);
    drawn = src; drawn_w = w; drawn_h = h; drawn_pitch = pitch;
    ++draws;
}

int __wrap_open(const char *path, int flags, ...)
{
    assert(flags == O_RDWR);
    if (!strcmp(path, "/dev/dis")) return 5;
    assert(!strcmp(path, "/dev/fb0"));
    return 6;
}
int __wrap_close(int fd) { assert(fd == 5 || fd == 6); return 0; }
/* hcfb_update() scales both edges. SET_LEFTTOP only stages the origin until
 * SET_SCALE or FBIOPAN_DISPLAY commits it to the display controller. */
static void latch_view(void)
{
    unsigned x = (unsigned)origin.left * scale_tuple.h_mul / scale_tuple.h_div;
    unsigned y = (unsigned)origin.top * scale_tuple.v_mul / scale_tuple.v_div;
    unsigned right = (origin.left + var.xres) * scale_tuple.h_mul / scale_tuple.h_div;
    unsigned bottom = (origin.top + var.yres) * scale_tuple.v_mul / scale_tuple.v_div;
    visible = (struct dis_area){x, y, right - x, bottom - y};
}

int __wrap_ioctl(int fd, unsigned long req, ...)
{
    va_list ap;
    va_start(ap, req);
    if (req == HCFBIOSET_MMAP_CACHE) {
        assert(fd == 6 && va_arg(ap, int) == HCFB_MMAP_NO_CACHE);
        va_end(ap);
        return 0;
    }
    void *p = va_arg(ap, void *);
    va_end(ap);
    assert(fd == (req == DIS_GET_SCREEN_INFO ? 5 : 6));
    switch (req) {
    case DIS_GET_SCREEN_INFO:
        ((struct dis_screen_info *)p)->area =
            hdmi ? (struct dis_area){0, 0, 1920, 1080} :
                   (struct dis_area){0, 0, rotated ? 480 : 640, rotated ? 854 : 480};
        break;
    case FBIOGET_VSCREENINFO: *(struct fb_var_screeninfo *)p = var; break;
    case FBIOPUT_VSCREENINFO: var = *(struct fb_var_screeninfo *)p; break;
    case FBIOGET_FSCREENINFO: {
        struct fb_fix_screeninfo *f = p;
        f->smem_len = sizeof(vram);
        f->line_length = stride = (var.xres * 2 + 31) & ~31u;
        break;
    }
    case HCFBIOSET_SCALE:
        scale_tuple = *(hcfb_scale_t *)p;
        latch_view();
        ++views;
        break;
    case HCFBIOSET_SET_LEFTTOP_POS:
        if (reject_origin) { reject_origin = 0; return -1; }
        origin = *(hcfb_lefttop_pos_t *)p;
        break;
    case FBIOPAN_DISPLAY:
        if (reject_pan) return -1;
        var.yoffset = ((struct fb_var_screeninfo *)p)->yoffset;
        latch_view();
        ++pans;
        break;
    default: assert(0);
    }
    return 0;
}
void *__wrap_mmap(void *addr, size_t len, int prot, int flags, int fd, off_t off)
{
    assert(!addr && len <= sizeof(vram) && prot == (PROT_READ|PROT_WRITE));
    assert(flags == MAP_SHARED && fd == 6 && !off);
    return vram;
}
int __wrap_munmap(void *p, size_t len) { assert(p == vram && len <= sizeof(vram)); return 0; }

static int present(int w, int h, int mode, double aspect)
{
    return game_display_present(source, w, h, sizeof(source[0]), mode, aspect,
                                rotated ? 854 : 640, 480);
}

/* The closest achievable center on each axis, independent of how PicoArch
 * chooses an origin. Direct scanout can move only in whole source pixels. */
static void check_axis(unsigned panel, unsigned size, unsigned start, unsigned div)
{
    assert(start + size <= panel);
    int gap = (int)(panel - size);
    int error = abs(2 * (int)start - gap);
    for (unsigned source_pixel = 0; ; ++source_pixel) {
        int pixel = source_pixel * size / div;
        if (pixel > gap) break;
        assert(error <= abs(2 * pixel - gap));
    }
}

static void check_gb_modes(void *driver, int direct, int portrait)
{
    static const struct {
        int mode;
        double aspect;
        int r36_w, r36_h, sf_w, sf_h;
    } cases[] = {
        {SCALE_SIZE_NONE,   0,       480, 432, 480, 432},
        {SCALE_SIZE_ASPECT, 10.0/9,  533, 480, 533, 480},
        {SCALE_SIZE_ASPECT, 4.0/3,   640, 480, 640, 480},
        {SCALE_SIZE_ASPECT, 16.0/9,  640, 360, 853, 480},
        {SCALE_SIZE_ASPECT, 3.0/2,   640, 427, 720, 480},
        {SCALE_SIZE_ASPECT, 5.0/4,   600, 480, 600, 480},
        {SCALE_SIZE_ASPECT, 8.0/7,   549, 480, 549, 480},
        {SCALE_SIZE_ASPECT, 16.0/10, 640, 400, 768, 480},
        {SCALE_SIZE_FULL,   0,       640, 480, 854, 480}
    };
    rotated = portrait;
    game_display_init(driver, direct);
    int start_views = views, start_inits = inits;
    for (unsigned i = 0; i < sizeof(cases)/sizeof(cases[0]); ++i) {
        int w = portrait ? cases[i].sf_w : cases[i].r36_w;
        int h = portrait ? cases[i].sf_h : cases[i].r36_h;
        assert(present(160, 144, cases[i].mode, cases[i].aspect));
        assert(scale_tuple.h_mul == (portrait ? h : w));
        assert(scale_tuple.v_mul == (portrait ? w : h));
        assert(visible.w == (portrait ? h : w) && visible.h == (portrait ? w : h));
        check_axis(portrait ? 480 : 640, visible.w, visible.x, scale_tuple.h_div);
        check_axis(portrait ? 854 : 480, visible.h, visible.y, scale_tuple.v_div);
        if (portrait && cases[i].mode == SCALE_SIZE_NONE)
            assert(visible.x == 24 && visible.y == 187);
        assert(present(160, 144, cases[i].mode, cases[i].aspect));
        assert(views == start_views + (int)i + 1);
        assert(inits == start_inits + !direct);
    }
    game_display_leave();
    assert(!origin.left && !origin.top && !visible.x && !visible.y);
    assert(scale_tuple.h_div == 640 && scale_tuple.v_div == 480);
    assert(scale_tuple.h_mul == (portrait ? 480 : 640) && scale_tuple.v_mul == (portrait ? 854 : 480));
}

static void check_integer_modes(void *driver, int portrait)
{
    static const int sizes[][2] = {{256,240}, {160,144}, {256,224},
                                    {512,224}, {240,160}, {343,193}};
    rotated = portrait;
    game_display_init(driver, !portrait);
    int pw = portrait ? 854 : 640;
    for (unsigned i = 0; i < sizeof(sizes) / sizeof(sizes[0]); ++i) {
        int w = sizes[i][0], h = sizes[i][1];
        int n = pw / w < 480 / h ? pw / w : 480 / h;
        assert(present(w, h, SCALE_SIZE_NONE, 16.0 / 9));
        assert(visible.w == n * (portrait ? h : w));
        assert(visible.h == n * (portrait ? w : h));
        check_axis(portrait ? 480 : pw, visible.w, visible.x, scale_tuple.h_div);
        check_axis(portrait ? pw : 480, visible.h, visible.y, scale_tuple.v_div);
        if (portrait) assert(drawn == source && drawn_w == w && drawn_h == h);
    }
    game_display_leave();
    rotated = 0;
}

int main(void)
{
    var.xres = 640; var.yres = 480; var.bits_per_pixel = 16;
    var.red.offset = 11; var.red.length = 5;
    var.green.offset = 5; var.green.length = 6; var.blue.length = 5;
    void *driver = dlopen(NULL, RTLD_NOW);
    assert(driver);
    game_display_init(driver, 1);

    /* A real 320x240 game, padded core stride. Hardware sees native pixels. */
    source[7][13] = 0x7bef;
    assert(present(320, 240, SCALE_SIZE_ASPECT, 16.0/9));
    assert(scale_tuple.h_div == 320 && scale_tuple.v_div == 240);
    assert(scale_tuple.h_mul == 640 && scale_tuple.v_mul == 360 && visible.x == 0 && visible.y == 60);
    assert(*(uint16_t *)(vram + stride * (var.yoffset + 7) + 26) == 0x7bef);
    unsigned first = var.yoffset;
    for (int i = 0; i < 59; ++i) assert(present(320, 240, SCALE_SIZE_ASPECT, 16.0/9));
    assert(views == 1 && pans == 60 && var.yoffset != first);
    assert(present(160, 144, SCALE_SIZE_NONE, 0));
    assert(scale_tuple.h_mul == 480 && scale_tuple.v_mul == 432 && visible.x == 81 && visible.y == 24);
    assert(present(640, 480, SCALE_SIZE_ASPECT, 1));
    assert(scale_tuple.h_mul == 480 && visible.x == 80);
    game_display_leave();
    assert(var.xres == 640 && var.yres == 480 && !origin.left && !origin.top);

    game_display_init(driver, 0);
    assert(present(320, 240, SCALE_SIZE_ASPECT, 16.0/9));
    assert(drawn == source && drawn_w == 320 && drawn_h == 240);
    assert(scale_tuple.h_mul == 640 && scale_tuple.v_mul == 360 && visible.y == 60);
    game_display_leave();
    draws = 0;
    rotated = 1;
    assert(present(256, 224, SCALE_SIZE_ASPECT, 4.0/3));
    assert(drawn == source && drawn_w == 256 && drawn_h == 224 && drawn_pitch == sizeof(source[0]));
    /* A 480 -> 640 axis can place this edge at 106 or 108, never 107. */
    assert(scale_tuple.h_mul == 480 && scale_tuple.v_mul == 640 && visible.x == 0 && visible.y == 106);
    int base = views;
    for (int i = 0; i < 60; ++i) assert(present(256, 224, SCALE_SIZE_ASPECT, 4.0/3));
    assert(views == base && draws == 61);
    assert(present(240, 160, SCALE_SIZE_ASPECT, 1.5));
    assert(scale_tuple.v_mul == 720 && visible.x == 0 && visible.y == 67);
    assert(present(606, 748, SCALE_SIZE_NONE, 0));
    assert(drawn_w == 606 && drawn_h == 748 && scale_tuple.h_mul == 480 && scale_tuple.v_mul == 389);
    int grown = inits;
    assert(present(343, 193, SCALE_SIZE_FULL, 0));
    assert(present(606, 748, SCALE_SIZE_FULL, 0));
    assert(inits == grown && scale_tuple.h_mul == 480 && scale_tuple.v_mul == 854);
    reject_origin = 1;
    assert(!present(240, 160, SCALE_SIZE_ASPECT, 1.5));
    assert(!origin.left && !origin.top && inits == grown + 1);
    assert(!present(240, 160, SCALE_SIZE_ASPECT, 1.5) && inits == grown + 1);
    game_display_leave();
    reject_origin = 0;
    check_gb_modes(driver, 0, 0);
    check_gb_modes(driver, 0, 1);
    check_gb_modes(driver, 1, 0);

    /* A new launcher process can inherit a dead game's offset. Leave HDMI alone. */
    rotated = 1;
    origin = (hcfb_lefttop_pos_t){24, 187};
    scale_tuple = (hcfb_scale_t){640, 480, 432, 480};
    hdmi = 1;
    game_display_restore_launcher(854, 480);
    assert(origin.left == 24 && origin.top == 187);
    assert(scale_tuple.h_mul == 432 && scale_tuple.v_mul == 480);
    hdmi = 0;
    game_display_restore_launcher(854, 480);
    assert(!origin.left && !origin.top && !visible.x && !visible.y);
    assert(scale_tuple.h_mul == 480 && scale_tuple.v_mul == 854);

    /* GBA fits at exactly 3x on SF3000, but only 2x fits the R36SX width. */
    game_display_init(driver, 0);
    assert(present(240, 160, SCALE_SIZE_NONE, 1.5));
    assert(scale_tuple.h_mul == 480 && scale_tuple.v_mul == 720 && visible.x == 0 && visible.y == 67);
    assert(present(240, 160, SCALE_SIZE_ASPECT, 1.5));
    assert(scale_tuple.h_mul == 480 && scale_tuple.v_mul == 720 && visible.x == 0 && visible.y == 67);
    game_display_leave();
    assert(!origin.left && !origin.top && !visible.x && !visible.y);
    rotated = 0;
    assert(present(240, 160, SCALE_SIZE_NONE, 1.5));
    assert(scale_tuple.h_mul == 480 && scale_tuple.v_mul == 320 && visible.x == 80 && visible.y == 80);
    assert(present(240, 160, SCALE_SIZE_ASPECT, 1.5));
    assert(scale_tuple.h_mul == 640 && scale_tuple.v_mul == 427 && visible.y == 26);
    game_display_leave();
    assert(!origin.left && !origin.top && !visible.x && !visible.y);

    /* Odd width, non-image bytes in both strides, and an error on the next flip. */
    game_display_init(driver, 1);
    memset(vram, 0xa5, sizeof(vram));
    for (int page = 0; page < 2; ++page) {
        source[1][158] = 0x34ab + page;
        assert(present(159, 144, SCALE_SIZE_ASPECT, 0));
        const uint8_t *row = vram + (var.yoffset + 1) * stride;
        assert(((const uint16_t *)row)[158] == source[1][158] && row[318] == 0xa5);
        assert(var.yoffset == (page ? 0u : 144u));
    }
    reject_pan = 1;
    assert(!present(159, 144, SCALE_SIZE_ASPECT, 0));
    assert(!locks && !origin.left && !origin.top);
    assert(var.xres == 640 && var.yres == 480 && !var.yoffset);
    reject_pan = 0;
    check_integer_modes(driver, 0);
    check_integer_modes(driver, 1);
    dlclose(driver);
    puts("Game display checks passed");
    return 0;
}
