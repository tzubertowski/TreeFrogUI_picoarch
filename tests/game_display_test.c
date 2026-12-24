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
static hcfb_enhance_t enhance = {50, 50, 50, 50, 0, 1};
static int enhance_sets;
static unsigned char rotate_prop[8];
static int rotate_len;
static uint16_t ui_src[480][900];

FILE *__real_fopen(const char *path, const char *mode);
FILE *__wrap_fopen(const char *path, const char *mode)
{
    if (strcmp(path, "/proc/device-tree/hcrtos/rotate/rotate"))
        return __real_fopen(path, mode);
    return rotate_len < 0 || !rotate_len ? NULL : fmemopen(rotate_prop, rotate_len, "rb");
}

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
    case HCFBIOGET_ENHANCE: *(hcfb_enhance_t *)p = enhance; break;
    case HCFBIOSET_ENHANCE:
        enhance = *(hcfb_enhance_t *)p;
        ++enhance_sets;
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
static void set_rotation(unsigned angle, int len)
{
    reject_pan = reject_origin = 0;
    memset(rotate_prop, 0, sizeof rotate_prop);
    for (int i = 0; i < 4; ++i) rotate_prop[i] = angle >> (24 - 8 * i);
    rotate_len = len;
}

static int present_ui(void)
{
    return game_display_present_ui(ui_src, 854, 480, sizeof ui_src[0], 854, 480);
}

/* The page on screen must be the frame turned a quarter, pixel for pixel. */
static void check_ui_page(int clockwise)
{
    assert(var.xres == 480 && var.yres == 854);
    for (int y = 0; y < 854; ++y) {
        const uint16_t *row = (const uint16_t *)(vram + (var.yoffset + y) * stride);
        for (int x = 0; x < 480; ++x)
            assert(row[x] == (clockwise ? ui_src[479 - x][y] : ui_src[x][853 - y]));
    }
}

static void check_ui_session(void *driver, unsigned angle, int clockwise)
{
    struct fb_var_screeninfo before = var;
    rotated = 1;
    set_rotation(angle, 4);
    game_display_init(driver, 0);
    memset(ui_src, 0, sizeof ui_src);
    enhance = (hcfb_enhance_t){40, 41, 42, 43, 0, 1};
    int sets = enhance_sets, flips = pans;

    for (int y = 0; y < 480; ++y)
        for (int x = 0; x < 854; ++x) ui_src[y][x] = (uint16_t)(x * 31 + y * 17 + 1);
    assert(present_ui());
    check_ui_page(clockwise);
    assert(scale_tuple.h_div == 480 && scale_tuple.v_div == 854);
    assert(scale_tuple.h_mul == 480 && scale_tuple.v_mul == 854);
    assert(visible.x == 0 && visible.y == 0 && visible.w == 480 && visible.h == 854);
    assert(enhance.sharpness == 5 && enhance.brightness == 50 && enhance.contrast == 50 &&
           enhance.saturation == 50 && enhance.hue == 50 && enhance.cscmode == 1);
    assert(enhance_sets == sets + 1 && pans == flips + 1);

    /* The second page is filled on the next flip; after that an unchanged frame
     * flips nothing, and every change shows on whichever page is next. */
    assert(present_ui() && pans == flips + 2);
    check_ui_page(clockwise);
    assert(present_ui() && pans == flips + 2);
    unsigned seed = angle;
    for (int step = 0; step < 120; ++step) {
        seed = seed * 1103515245u + 12345u;
        int kind = (seed >> 16) % 4, x = (seed >> 3) % 854, y = (seed >> 9) % 480;
        if (kind == 0) {
            /* no change */
        } else if (kind == 1) {
            ui_src[y][x] = (uint16_t)seed;
        } else if (kind == 2) {
            for (int i = 0; i < 854; ++i) ui_src[y][i] = (uint16_t)(seed + i);
        } else {
            for (int j = 0; j < 480; ++j)
                for (int i = 0; i < 854; ++i) ui_src[j][i] ^= (uint16_t)(seed >> 4);
        }
        int before_pans = pans;
        assert(present_ui());
        check_ui_page(clockwise);
        assert(kind != 0 || pans == before_pans);
    }

    assert(enhance_sets == sets + 1);
    game_display_leave();
    assert(var.xres == before.xres && var.yres == before.yres);
    assert(enhance_sets == sets + 2 && enhance.sharpness == 0 && enhance.brightness == 40 &&
           enhance.contrast == 41 && enhance.saturation == 42 && enhance.hue == 43);
}

/* Anything that cannot be trusted takes the stock path and touches nothing. */
static void check_ui_refused(void *driver, unsigned angle, int len, int panel_rotated)
{
    struct fb_var_screeninfo before = var;
    rotated = panel_rotated;
    set_rotation(angle, len);
    game_display_init(driver, 0);
    int sets = enhance_sets, flips = pans, views_before = views;
    assert(!present_ui());
    assert(!present_ui());
    assert(enhance_sets == sets && pans == flips && views == views_before);
    assert(var.xres == before.xres && var.yres == before.yres && !locks);
}

static void check_ui_failure_restores(void *driver)
{
    struct fb_var_screeninfo before = var;
    rotated = 1;
    set_rotation(270, 4);
    game_display_init(driver, 0);
    memset(ui_src, 0, sizeof ui_src);
    enhance = (hcfb_enhance_t){50, 50, 50, 50, 0, 1};
    assert(present_ui());
    ui_src[3][3] = 1;
    reject_pan = 1;
    assert(!present_ui());
    reject_pan = 0;
    assert(var.xres == before.xres && var.yres == before.yres && enhance.sharpness == 0);
    assert(!present_ui());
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

    check_ui_session(driver, 270, 1);
    check_ui_session(driver, 90, 0);
    check_ui_failure_restores(driver);
    check_ui_refused(driver, 270, -1, 1);   /* property missing */
    check_ui_refused(driver, 270, 3, 1);    /* short property */
    check_ui_refused(driver, 270, 8, 1);    /* longer than a cell */
    check_ui_refused(driver, 180, 4, 1);    /* a panel that is not a quarter turn */
    check_ui_refused(driver, 0, 4, 1);
    check_ui_refused(driver, 270, 4, 0);    /* landscape panel */
    dlclose(driver);
    puts("Game display checks passed");
    return 0;
}
