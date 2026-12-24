/* Game-only RGB565 presentation. The display controller scales fb0 and
 * positions it on the panel. The stock painter handles rotation and page flips. */
#include "game_display.h"
#include "ge_rotate.h"

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/time.h>
#include <pthread.h>
#include <unistd.h>
#include <hcuapi/dis.h>
#include <hcuapi/fb.h>

extern void dbg_log(const char *fmt, ...);

static int (*surface_init)(int, int, int);
static void (*surface_deinit)(void);
static void (*draw)(const void *, int, int, int, int, int);
static void (*lock_video)(void), (*unlock_video)(void);
static void (*driver_aspect)(int);

static int fb = -1, active, unavailable, portrait, direct_scanout, ui_native;
static struct fb_var_screeninfo saved, scanout;
static unsigned char *pages;
static size_t map_size, stride;
static int surface_w, surface_h;
static struct dis_area output;
static const char *failed_step;
static int last_w, last_h, last_mode;
static double last_aspect;

/* Launcher frames on a portrait panel: rotated into a native-size fb0, so the
 * controller never resamples them. img is the rotated frame, prev the last
 * frame seen; r0..r1 are the source rows the previous flip changed. */
struct ui_frame {
    uint16_t *img, *prev;
    int w, h, cw, full, r0, r1;
};
static struct ui_frame uf;
/* GE path: a staging copy of the frame behind the two fb0 pages. */
static struct ge_buf ge_src;
static uint32_t fb_phys;
static size_t stage_off;
static unsigned char *stage;   /* cached mapping: the CPU writes it quickly */
static size_t stage_len;
static int ge_on;
/* The user's settings, see game_display_set_ge(). Without prescale the GE gets
 * the core's own pixels and the display does all the scaling. */
static int ge_wanted, ge_prescaling = 1;
/* The GE failed this session: stay on the stock painter. */
static int ge_failed;
static int game_ge;
/* Whole-number prescale of core frames: the display scaler always filters, so
 * give it as little stretching to do as possible. */
static int game_n = 1;
static hcfb_enhance_t enh_saved;
static int enh_have;

void game_display_init(void *driver, int direct)
{
    surface_init = dlsym(driver, "fbdev_init");
    surface_deinit = dlsym(driver, "fbdev_deinit");
    draw = dlsym(driver, "fbdev_draw_frame");
    lock_video = dlsym(driver, "video_driver_mutex_lock");
    unlock_video = dlsym(driver, "video_driver_mutex_unlock");
    driver_aspect = dlsym(driver, "fbdev_video_aspect_ratio");
    unavailable = 0;
    direct_scanout = direct;
}

void game_display_set_ge(int enabled, int prescale)
{
    enabled = !!enabled;
    prescale = !!prescale;
    if (enabled == ge_wanted && prescale == ge_prescaling) return;
    /* Start over: the next frame builds the surface for the new choice. */
    if (active) game_display_leave();
    ge_wanted = enabled;
    ge_prescaling = prescale;
    ge_failed = 0;          /* changing a setting asks for another try */
}

/* Largest centered game rectangle. Oversized Integer uses aspect-fit when
 * even a 1x source would clip. Calculated on geometry/option changes only. */
static struct dis_area game_rect(int pw, int ph, int w, int h, int mode, double aspect)
{
    int dw = pw, dh = ph;
    int n = pw / w < ph / h ? pw / w : ph / h;
    if (mode == SCALE_SIZE_NONE && n > 0) {
        dw = w * n;
        dh = h * n;
    } else if (mode != SCALE_SIZE_FULL) {
        if (mode == SCALE_SIZE_NONE || !(aspect > 0))
            aspect = (double)w / h;
        if (aspect >= (double)pw / ph)
            dh = (int)(pw / aspect + 0.5);
        else
            dw = (int)(ph * aspect + 0.5);
        if (dh < 1) dh = 1;
        if (dw < 1) dw = 1;
    }
    return (struct dis_area){ (pw - dw) / 2, (ph - dh) / 2, dw, dh };
}

static int lcd_output(int pw, int ph, struct dis_area *area)
{
    struct dis_screen_info info = { .distype = DIS_TYPE_HD };
    int dis = open("/dev/dis", O_RDWR);
    if (dis < 0) return -1;
    int rc = ioctl(dis, DIS_GET_SCREEN_INFO, &info);
    close(dis);
    if (rc < 0) return -1;
    /* HDMI has its own output policy, including overscan and origin. */
    *area = info.area;
    return !area->x && !area->y && ((area->w == pw && area->h == ph) ||
                                     (area->w == ph && area->h == pw)) ? 0 : -1;
}

static void restore_ui_view(int fd, const struct fb_var_screeninfo *ui, const struct dis_area *panel)
{
    hcfb_lefttop_pos_t origin = {0, 0};
    if (ioctl(fd, HCFBIOSET_SET_LEFTTOP_POS, &origin) < 0)
        perror("Could not reset LCD framebuffer origin");
    if (ui->bits_per_pixel == 16 && ui->xres && ui->xres <= UINT16_MAX &&
        ui->yres && ui->yres <= UINT16_MAX) {
        hcfb_scale_t full = {ui->xres, ui->yres, panel->w, panel->h};
        if (ioctl(fd, HCFBIOSET_SCALE, &full) < 0)
            perror("Could not restore LCD framebuffer scale");
    }
}

void game_display_restore_launcher(int pw, int ph)
{
    struct dis_area area;
    if (lcd_output(pw, ph, &area) < 0) return;
    int fd = open("/dev/fb0", O_RDWR);
    if (fd >= 0) {
        struct fb_var_screeninfo ui = {0};
        ioctl(fd, FBIOGET_VSCREENINFO, &ui);
        restore_ui_view(fd, &ui, &area);
        close(fd);
    }
}

static int open_game(int pw, int ph)
{
    if (lcd_output(pw, ph, &output) < 0) return -1;
    portrait = output.w == ph && output.h == pw;
    if ((direct_scanout && portrait && !ui_native) || (ui_native && !portrait) || !surface_init || !surface_deinit || !draw || !lock_video ||
        !unlock_video || !driver_aspect) return -1;
    fb = open("/dev/fb0", O_RDWR);
    if (fb < 0 || ioctl(fb, FBIOGET_VSCREENINFO, &saved) < 0) return -1;
    if (!saved.xres || !saved.yres || saved.bits_per_pixel != 16) return -1;
    lock_video();
    surface_deinit(); /* joins the UI painter before changing its framebuffer */
    unlock_video();
    active = 1;
    return 0;
}

static void unmap_pages(void)
{
    if (pages) munmap(pages, map_size);
    pages = NULL;
    if (stage) munmap(stage, stage_len);
    stage = NULL;
}

static int ui_rotation(void);

static int set_surface(int w, int h)
{
    if (!direct_scanout && !ui_native && !game_ge) {
        /* Keep the same canvas across zoom/resolution changes. Grow only if
         * necessary, so a 606x748 / 343x193 game doesn't restart its painter. */
        if (surface_w >= w && surface_h >= h) return 0;
        int cw = surface_w > w ? surface_w : w;
        int ch = surface_h > h ? surface_h : h;
        if (cw < 640) cw = 640;
        if (ch < 480) ch = 480;
        cw = (cw + 1) & ~1;
        struct fb_fix_screeninfo fix;
        if (ioctl(fb, FBIOGET_FSCREENINFO, &fix) < 0 ||
            (uint64_t)cw * ch * 2 * 3 > fix.smem_len) return -1;
        lock_video();
        driver_aspect(0); /* Let the stock painter fill its entire working surface. */
        int rc = surface_init(cw, ch, 1);
        unlock_video();
        if (rc < 0) return -1;
        surface_w = cw;
        surface_h = ch;
        return 0;
    }

    /* The R36SX safe driver disables HCGE. Scan native pixels from fb0
     * and let the display controller do all resizing on this board. */
    if (surface_w == w && surface_h == h) return 0;
    unmap_pages();
    scanout = saved;
    scanout.xres = scanout.xres_virtual = w;
    scanout.yres = h;
    scanout.yres_virtual = 2 * h;
    scanout.xoffset = scanout.yoffset = 0;
    scanout.activate = FB_ACTIVATE_NOW;
    struct fb_fix_screeninfo fix;
    if (ioctl(fb, FBIOGET_FSCREENINFO, &fix) < 0 ||
        (uint64_t)w * h * 4 > fix.smem_len ||
        ioctl(fb, FBIOPUT_VSCREENINFO, &scanout) < 0 ||
        ioctl(fb, FBIOGET_VSCREENINFO, &scanout) < 0 ||
        ioctl(fb, FBIOGET_FSCREENINFO, &fix) < 0 ||
        scanout.xres != (unsigned)w || scanout.yres != (unsigned)h ||
        scanout.xoffset || scanout.yoffset || scanout.bits_per_pixel != 16 ||
        scanout.red.offset != 11 || scanout.green.offset != 5 || scanout.blue.offset != 0 ||
        scanout.red.length != 5 || scanout.green.length != 6 || scanout.blue.length != 5 ||
        scanout.yres_virtual < 2u * h || fix.line_length < 2u * w ||
        (uint64_t)fix.line_length * h * 2 > fix.smem_len) return -1;
    stride = fix.line_length;
    map_size = stride * h * 2;
    fb_phys = fix.smem_start;
    stage_off = 0;
    if (ui_native || game_ge) {
        size_t off = (map_size + 4095) & ~(size_t)4095, len = (size_t)w * h * 2;
        if (off + len <= fix.smem_len) {
            stage_off = off;
            map_size = off + len;
        }
    }
    /* The driver maps cached memory and flushes before DMA. Request an
     * uncached game mapping so the scanout sees the copy immediately. */
    if (ioctl(fb, HCFBIOSET_MMAP_CACHE, HCFB_MMAP_NO_CACHE) < 0) return -1;
    void *p = mmap(NULL, map_size, PROT_READ | PROT_WRITE, MAP_SHARED, fb, 0);
    if (p == MAP_FAILED) return -1;
    pages = p;
    if (stage_off) {
        /* The cache mode applies per mmap call, so only this part is cached. */
        stage_len = map_size - stage_off;
        if (ioctl(fb, HCFBIOSET_MMAP_CACHE, HCFB_MMAP_CACHE) < 0) return -1;
        void *s = mmap(NULL, stage_len, PROT_READ | PROT_WRITE, MAP_SHARED, fb, (off_t)stage_off);
        ioctl(fb, HCFBIOSET_MMAP_CACHE, HCFB_MMAP_NO_CACHE);
        if (s == MAP_FAILED) return -1;
        stage = s;
    }
    surface_w = w;
    surface_h = h;
    return 0;
}

/* HCFB displays floor(origin * scaled / surface). Pick the source origin
 * whose two visible borders differ least, including at integer zoom. */
static unsigned centered_origin(unsigned panel, unsigned scaled, unsigned surface)
{
    unsigned gap = panel - scaled;
    if (!gap) return 0;
    unsigned upper = (((gap + 1) / 2) * surface + scaled - 1) / scaled;
    unsigned before = (upper - 1) * scaled / surface;
    unsigned after = upper * scaled / surface;
    return before + after >= gap ? upper - 1 : upper;
}

static int set_view(int pw, int ph, int w, int h, int mode, double aspect)
{
    struct dis_area r = game_rect(pw, ph, w, h, mode, aspect);
    hcfb_scale_t scale = { surface_w, surface_h,
                           portrait ? r.h : r.w, portrait ? r.w : r.h };
    unsigned left = centered_origin(output.w, scale.h_mul, surface_w);
    unsigned top = centered_origin(output.h, scale.v_mul, surface_h);
    if (left > UINT16_MAX || top > UINT16_MAX) { errno = ERANGE; return -1; }
    hcfb_lefttop_pos_t pos = {left, top};
    /* SET_LEFTTOP stages source coordinates. SET_SCALE latches both. */
    if (ioctl(fb, HCFBIOSET_SET_LEFTTOP_POS, &pos) < 0 ||
        ioctl(fb, HCFBIOSET_SCALE, &scale) < 0) return -1;
    dbg_log("Game viewport: %dx%d in %dx%d at %u,%u %ux%u (%s)\n",
            w, h, pw, ph, r.x, r.y, r.w, r.h, portrait ? "rotated" : "landscape");
    return 0;
}

static void ge_wait(void);

void game_display_leave(void)
{
    ge_wait();
    ge_rotate_close();
    ge_on = 0;
    unmap_pages();
    if (active) {
        if (direct_scanout || ui_native || game_ge) {
            /* Drop the native resolution before the stock painter
             * takes over again (also covers a partly configured raw mode). */
            struct fb_var_screeninfo restore = saved;
            restore.activate = FB_ACTIVATE_NOW;
            ioctl(fb, FBIOPUT_VSCREENINFO, &restore);
        }
        lock_video();
        driver_aspect(1);
        int rc = surface_init(saved.xres, saved.yres, 1);
        if (rc < 0)
            fprintf(stderr, "Could not restore stock game display surface\n");
        /* fb0 scale and origin can survive surface reinitialization and exec. */
        restore_ui_view(fb, &saved, &output);
        unlock_video();
    }
    if (enh_have && fb >= 0) ioctl(fb, HCFBIOSET_ENHANCE, &enh_saved);
    enh_have = 0;
    if (fb >= 0) close(fb);
    fb = -1;
    free(uf.img);
    free(uf.prev);
    memset(&uf, 0, sizeof uf);
    active = ui_native = game_ge = surface_w = surface_h = last_w = last_h = 0;
}

static int display_failed(int w, int h, int pw, int ph)
{
    dbg_log("Game display fallback: %s, src=%dx%d panel=%dx%d errno=%d\n",
            failed_step, w, h, pw, ph, errno);
    game_display_leave();
    unavailable = 1;
    fprintf(stderr, "Game viewport unavailable; using stock hardware fit/fill\n");
    return 0;
}

static struct ge_buf ge_page(unsigned yoffset);

/* Rotates a w x h core frame into the h x w back page. The display controller
 * does the scaling. 0 = shown, -1 = GE unusable. */
static long us_now(void)
{
    struct timeval t;
    gettimeofday(&t, NULL);
    return t.tv_sec * 1000000L + t.tv_usec;
}

/* The GE blit and page flip run here, so the core does not wait for them.
 * While job_busy is set, the worker owns the staging buffer and scanout. */
static pthread_mutex_t job_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t job_cond = PTHREAD_COND_INITIALIZER;
static int job_thread, job_busy, job_failed;
static struct {
    struct ge_buf src, dst;
    int w, h;
    unsigned yoffset;
} job;

static void *ge_worker(void *arg)
{
    (void)arg;
    pthread_mutex_lock(&job_lock);
    for (;;) {
        while (!job_busy) pthread_cond_wait(&job_cond, &job_lock);
        pthread_mutex_unlock(&job_lock);
        int failed = ge_rotate_blit(&job.src, &job.dst, job.w, job.h);
        if (!failed) {
            scanout.yoffset = job.yoffset;
            scanout.activate = FB_ACTIVATE_VBL;
            failed = ioctl(fb, FBIOPAN_DISPLAY, &scanout) < 0;
        }
        pthread_mutex_lock(&job_lock);
        job_failed |= failed;
        job_busy = 0;
        pthread_cond_broadcast(&job_cond);
    }
    return NULL;
}

/* Call before touching the staging buffer, the mappings or the GE. */
static void ge_wait(void)
{
    pthread_mutex_lock(&job_lock);
    while (job_busy) pthread_cond_wait(&job_cond, &job_lock);
    pthread_mutex_unlock(&job_lock);
}

static int ge_game_frame(const void *src, int w, int h, int pitch)
{
    if (!stage_off) return -1;
    long before = us_now();
    ge_wait();
    long waited = us_now() - before;
    if (job_failed) {
        job_failed = 0;
        return -1;
    }
    /* Whole-number upscale without a scaler: the CPU repeats each row n
     * times and the GE writes each turned line n times. */
    int n = game_n, sh = h * n;
    struct ge_buf in = { (uint16_t *)stage,
                         fb_phys + (uint32_t)stage_off, 2 * w };
    unsigned next = scanout.yoffset ? 0 : (unsigned)surface_h;
    struct ge_buf out = ge_page(next);
    if (!ge_on) {
        if (ge_rotate_open(&in, &out, w, sh, n, ui_rotation())) return -1;
        ge_on = 1;
        dbg_log("Game rotation: GE, %d blit(s)%s\n", n, ge_prescaling ? "" : ", no prescale");
    }
    long t0 = us_now();
    for (int y = 0; y < h; ++y) {
        const char *row = (const char *)src + (size_t)y * pitch;
        for (int k = 0; k < n; ++k)
            memcpy((char *)in.virt + (size_t)(y * n + k) * in.pitch, row, (size_t)in.pitch);
    }
    long t1 = us_now();
    if (!job_thread) {
        pthread_t id;
        if (pthread_create(&id, NULL, ge_worker, NULL)) return -1;
        pthread_detach(id);
        job_thread = 1;
    }
    /* ge_times holds the finished jobs: the worker is idle here. */
    static long copy, wait, frames;
    copy += t1 - t0;
    wait += waited;
    if (++frames == 120) {
        dbg_log("GE us/frame: copy=%ld wait=%ld | background: flush=%ld "
                "rotate=%ld fill=%ld\n", copy / 120, wait / 120, ge_times.flush / 120,
                ge_times.rotate / 120, ge_times.fill / 120);
        copy = wait = frames = 0;
        memset(&ge_times, 0, sizeof ge_times);
    }
    pthread_mutex_lock(&job_lock);
    job.src = in;
    job.dst = out;
    job.w = w;
    job.h = sh;
    job.yoffset = next;
    job_busy = 1;
    pthread_cond_broadcast(&job_cond);
    pthread_mutex_unlock(&job_lock);
    return 0;
}

int game_display_present(const void *src, int w, int h, int pitch,
                         enum scale_size mode, double aspect, int pw, int ph)
{
    if (unavailable || !src || w < 1 || h < 1 || w > UINT16_MAX - 1 ||
        h > UINT16_MAX || pitch < 2*w) return 0;
    if (!active) {
        failed_step = "open framebuffer or identify LCD";
        if (open_game(pw, ph) < 0) goto fail;
        game_ge = ge_wanted && !ge_failed && portrait && !direct_scanout && ui_rotation() >= 0;
    }
    if (w != last_w || h != last_h || (int)mode != last_mode || aspect != last_aspect) {
        failed_step = "configure game surface";
        ge_wait();
        if (game_ge) {
            /* The self-test holds for one size only: prove the new one. */
            ge_rotate_close();
            ge_on = 0;
        }
        game_n = 1;
        if (game_ge && ge_prescaling && w <= pw && h <= ph && pw <= 4096)
            game_n = pw / w < ph / h ? pw / w : ph / h;
        if (game_ge ? set_surface(h * game_n, w * game_n) < 0 : set_surface(w, h) < 0) {
            if (game_ge) goto stock;
            goto fail;
        }
        failed_step = "set hardware scale and origin";
        int n = game_ge ? game_n : 1;
        if (set_view(pw, ph, w * n, h * n, mode, aspect) < 0) {
            if (game_ge) goto stock;
            goto fail;
        }
        last_w = w;
        last_h = h;
        last_mode = mode;
        last_aspect = aspect;
    }
    if (game_ge) {
        if (ge_game_frame(src, w, h, pitch)) goto stock;
    } else if (!direct_scanout) {
        /* fbdev_draw_frame copies each native row before it signals the
         * painter. The core may reuse its buffer as soon as this returns. */
        lock_video();
        draw(src, 0, 0, w, h, pitch);
        unlock_video();
    } else {
        unsigned next = scanout.yoffset ? 0 : (unsigned)h;
        unsigned char *dst = pages + next * stride;
        if (stride == (size_t)pitch && pitch == w * 2) {
            memcpy(dst, src, (size_t)pitch * h);
        } else {
            for (int y = 0; y < h; ++y)
                memcpy(dst + y * stride, (const char *)src + (size_t)y * pitch, 2*w);
        }
        scanout.yoffset = next;
        scanout.activate = FB_ACTIVATE_VBL;
        if (ioctl(fb, FBIOPAN_DISPLAY, &scanout) < 0) {
            failed_step = "flip native game frame";
            goto fail;
        }
    }
    return 1;
stock:
    /* GE not usable for this core: restore, then use the stock painter. */
    dbg_log("Game rotation: stock painter\n");
    game_display_leave();
    ge_failed = 1;
    return game_display_present(src, w, h, pitch, mode, aspect, pw, ph);
fail:
    return display_failed(w, h, pw, ph);
}

/* The panel's clockwise rotation from the device tree: 270 on the SF3000. The
 * frame is turned back by the rest of the circle. Returns 1 for a clockwise
 * quarter turn, 0 for a counter-clockwise one, -1 for anything else. */
static int ui_rotation(void)
{
    unsigned char b[5];
    FILE *f = fopen("/proc/device-tree/hcrtos/rotate/rotate", "rb");
    if (!f) return -1;
    size_t n = fread(b, 1, sizeof b, f);
    fclose(f);
    if (n != 4) return -1;
    unsigned angle = (unsigned)b[0] << 24 | b[1] << 16 | b[2] << 8 | b[3];
    return angle == 270 ? 1 : angle == 90 ? 0 : -1;
}

/* The launcher is shown with neutral picture enhancement; the previous setting
 * comes back when the session ends. */
static void ui_enhance_neutral(void)
{
    hcfb_enhance_t e;
    if (ioctl(fb, HCFBIOGET_ENHANCE, &e) < 0) return;
    enh_saved = e;
    e = (hcfb_enhance_t){50, 50, 50, 50, 5, e.cscmode};
    enh_have = ioctl(fb, HCFBIOSET_ENHANCE, &e) == 0;
}

static void ui_rotate(struct ui_frame *u, const void *src, int pitch, int r0, int r1)
{
    int x0 = u->cw ? u->h - 1 - r1 : r0, x1 = u->cw ? u->h - 1 - r0 : r1;
    for (int ty = 0; ty < u->w; ty += 16) {
        int ye = ty + 16 < u->w ? ty + 16 : u->w;
        for (int x = x0; x <= x1; ++x) {
            int sr = u->cw ? u->h - 1 - x : x;
            const uint16_t *row = (const uint16_t *)((const char *)src + (size_t)sr * pitch);
            for (int y = ty; y < ye; ++y)
                u->img[(size_t)y * u->h + x] = row[u->cw ? y : u->w - 1 - y];
        }
    }
}

/* Brings img up to date with src. Returns 0 when nothing needs to be shown,
 * else 1 with the destination columns b0..b1 that the page to flip to lacks:
 * what changed now plus what the previous flip changed, because that page was
 * not written then. The first two flips cover everything. */
static int ui_update(struct ui_frame *u, const void *src, int pitch, int *b0, int *b1)
{
    int r0 = -1, r1 = -1;
    for (int y = 0; y < u->h; ++y) {
        const void *row = (const char *)src + (size_t)y * pitch;
        uint16_t *old = u->prev + (size_t)y * u->w;
        if (memcmp(row, old, 2 * (size_t)u->w)) {
            memcpy(old, row, 2 * (size_t)u->w);
            if (r0 < 0) r0 = y;
            r1 = y;
        }
    }
    if (r0 < 0 && !u->full) return 0;
    if (r0 >= 0) ui_rotate(u, src, pitch, r0, r1);

    int s0 = r0, s1 = r1;
    if (u->full) {
        s0 = 0;
        s1 = u->h - 1;
    } else if (u->r0 >= 0) {
        if (s0 < 0 || u->r0 < s0) s0 = u->r0;
        if (u->r1 > s1) s1 = u->r1;
    }
    u->r0 = r0;
    u->r1 = r1;
    if (u->full) u->full--;
    *b0 = u->cw ? u->h - 1 - s1 : s0;
    *b1 = u->cw ? u->h - 1 - s0 : s1;
    return 1;
}

static struct ge_buf ge_page(unsigned yoffset)
{
    return (struct ge_buf){ (uint16_t *)(pages + yoffset * stride),
                            fb_phys + (uint32_t)(yoffset * stride), (int)stride };
}

/* 1 = shown or unchanged, 0 = GE failed, -1 = flip failed. */
static int ge_present(const void *src, int pitch)
{
    int changed = uf.full != 0;
    for (int y = 0; y < uf.h; ++y) {
        const void *row = (const char *)src + (size_t)y * pitch;
        uint16_t *old = uf.prev + (size_t)y * uf.w;
        if (memcmp(row, old, 2 * (size_t)uf.w)) {
            memcpy(old, row, 2 * (size_t)uf.w);
            changed = 1;
        }
    }
    if (!changed) return 1;
    memcpy(ge_src.virt, uf.prev, 2 * (size_t)uf.w * uf.h);
    unsigned next = scanout.yoffset ? 0 : (unsigned)surface_h;
    struct ge_buf dst = ge_page(next);
    if (ge_rotate_blit(&ge_src, &dst, uf.w, uf.h)) return 0;
    uf.full = 0;
    scanout.yoffset = next;
    scanout.activate = FB_ACTIVATE_VBL;
    return ioctl(fb, FBIOPAN_DISPLAY, &scanout) < 0 ? -1 : 1;
}

int game_display_present_ui(const void *src, int w, int h, int pitch, int pw, int ph)
{
    ge_wait();
    if (unavailable || !src || w != pw || h != ph || pitch < 2 * w) return 0;
    if (!active) {
        failed_step = "open framebuffer or identify LCD";
        ui_native = 1;
        uf.cw = ui_rotation();
        if (uf.cw < 0 || open_game(pw, ph) < 0) goto fail;
        ui_enhance_neutral();
    }
    if (!surface_w) {
        failed_step = "configure native surface";
        if (set_surface(output.w, output.h) < 0) goto fail;
        failed_step = "set hardware scale and origin";
        if (set_view(pw, ph, w, h, SCALE_SIZE_FULL, 0) < 0) goto fail;
        uf.img = calloc((size_t)w * h, 2);
        uf.prev = calloc((size_t)w * h, 2);
        if (!uf.img || !uf.prev) goto fail;
        uf.w = w;
        uf.h = h;
        uf.full = 2;
        uf.r0 = -1;
        if (stage_off) {
            ge_src = (struct ge_buf){ (uint16_t *)stage,
                                      fb_phys + (uint32_t)stage_off, 2 * w };
            struct ge_buf back = ge_page((unsigned)surface_h);
            ge_on = !ge_rotate_open(&ge_src, &back, w, h, 1, uf.cw);
        }
        dbg_log("Launcher rotation: %s\n", ge_on ? "GE" : "CPU");
    }
    if (w != uf.w || h != uf.h) goto fail;

    if (ge_on) {
        failed_step = "flip GE launcher frame";
        int rc = ge_present(src, pitch);
        if (rc > 0) return 1;
        if (rc < 0) goto fail;
        /* Hand over to the CPU path with a complete rotated image. */
        dbg_log("GE: blit failed, using CPU rotation\n");
        ge_rotate_close();
        ge_on = 0;
        ui_rotate(&uf, src, pitch, 0, h - 1);
        uf.full = 2;
        uf.r0 = -1;
    }

    int b0, b1;
    if (!ui_update(&uf, src, pitch, &b0, &b1)) return 1;

    unsigned next = scanout.yoffset ? 0 : (unsigned)surface_h;
    unsigned char *dst = pages + next * stride;
    size_t from = 2 * (size_t)b0, len = 2 * (size_t)(b1 - b0 + 1);
    for (int y = 0; y < w; ++y)
        memcpy(dst + y * stride + from, (unsigned char *)uf.img + (size_t)y * 2 * h + from, len);
    scanout.yoffset = next;
    scanout.activate = FB_ACTIVATE_VBL;
    failed_step = "flip native launcher frame";
    if (ioctl(fb, FBIOPAN_DISPLAY, &scanout) < 0) goto fail;
    return 1;
fail:
    return display_failed(w, h, pw, ph);
}
