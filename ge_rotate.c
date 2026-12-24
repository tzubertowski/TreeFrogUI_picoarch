/* 90 degree rotation on the HiChip GE through the vendor libge.so.
 * State layout and flag values come from DevBobby-REP/DataFrogSF3000-SDK (MIT);
 * they are not a documented ABI, hence the self-test in ge_rotate_open(). */
#define _GNU_SOURCE
#include "ge_rotate.h"

#include <dlfcn.h>
#include <stdlib.h>
#include <string.h>
#ifdef __mips__
#include <sys/cachectl.h>
#endif

extern void dbg_log(const char *fmt, ...);

#define FMT_RGB565  0x200801u
#define SMF_ALL     0x00010000u
#define ROTATE90    0x00002000u
#define ROTATE270   0x00004000u
#define STATE_SIZE  0xe0

struct rect { int x, y, w, h; };

static void *lib, *ctx;
static int (*p_open)(void **);
static void (*p_close)(void *);
static void (*p_set_state)(void *, void *, uint32_t);
static char (*p_blit)(void *, struct rect *, int, int);
static int (*p_sync)(void *);
static uint32_t rot_flag;
/* The clockwise blit lands one column to the right (measured on SF3000). */
static int fix_shift;     /* 1: read a row early. 2: and CPU fills column 0. */

static void put(int off, uint32_t v) { memcpy((char *)ctx + off, &v, 4); }

int ge_rotate_blit(const struct ge_buf *src, const struct ge_buf *dst, int w, int h)
{
    if (!ctx) return -1;
    memset(ctx, 0, STATE_SIZE);      /* the state sits at the start of ctx */
    put(0x08, SMF_ALL);
    put(0x0c, rot_flag);
    put(0x48, FMT_RGB565);           /* destination: format, width, height */
    put(0x4c, h);
    put(0x50, w);
    put(0x5c, FMT_RGB565);           /* source */
    put(0x60, w);
    put(0x64, h);
    put(0xa0, 5);
    put(0xa4, 1);
    put(0xb0, dst->phys);
    put(0xb4, dst->pitch);
    /* Reading one row earlier moves the picture back one column. */
    put(0xb8, src->phys - (fix_shift ? (uint32_t)src->pitch : 0));
    put(0xbc, src->pitch);
#ifdef __mips__
    /* The GE reads RAM directly: write the source out of the CPU cache. */
    cacheflush((char *)src->virt, h * src->pitch, DCACHE);
#endif
    p_set_state(ctx, ctx, SMF_ALL);
    struct rect r = { 0, 0, w, h };
    if (!p_blit(ctx, &r, 0, 0)) return -1;
    if (p_sync(ctx)) return -1;
    if (fix_shift == 2) {
        /* Column 0 would sample outside the source: copy the last row there. */
        const uint16_t *last = src->virt + (size_t)(h - 1) * (src->pitch / 2);
        for (int y = 0; y < w; ++y)
            *(uint16_t *)((char *)dst->virt + (size_t)y * dst->pitch) = last[y];
    }
    return 0;
}

static uint16_t pattern(int x, int y) { return (uint16_t)(x * 31 + y * 1009 + 1); }

/* Wrong pixels, comparing dst (x, y) with the ideal image at (x - dx, y - dy). */
static int mismatches(const struct ge_buf *dst, int w, int h, int cw, int dx, int dy)
{
    int bad = 0;
    for (int y = 1; y < w - 1; ++y) {
        const uint16_t *row = (const uint16_t *)((const char *)dst->virt + (size_t)y * dst->pitch);
        for (int x = 1; x < h - 1; ++x) {
            int ix = x - dx, iy = y - dy;
            uint16_t want = cw ? pattern(iy, h - 1 - ix) : pattern(w - 1 - iy, ix);
            bad += row[x] != want;
        }
    }
    /* The outer border must be exact too when there is no shift. */
    if (!dx && !dy) {
        for (int y = 0; y < w; ++y) {
            const uint16_t *row = (const uint16_t *)((const char *)dst->virt + (size_t)y * dst->pitch);
            for (int x = 0; x < h; ++x) {
                if (y > 0 && y < w - 1 && x > 0 && x < h - 1) continue;
                bad += row[x] != (cw ? pattern(y, h - 1 - x) : pattern(w - 1 - y, x));
            }
        }
    }
    return bad;
}

static int self_test(const struct ge_buf *src, const struct ge_buf *dst, int w, int h, int cw)
{
    const uint32_t flags[2] = { cw ? ROTATE270 : ROTATE90, cw ? ROTATE90 : ROTATE270 };
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
            src->virt[(size_t)y * src->pitch / 2 + x] = pattern(x, y);
    /* Each flag as is, then the shift correction without and with CPU help. */
    for (int i = 0; i < (cw ? 4 : 2); ++i) {
        rot_flag = flags[i < 2 ? i : 0];
        fix_shift = i < 2 ? 0 : i - 1;
        for (int y = 0; y < w; ++y)
            memset((char *)dst->virt + (size_t)y * dst->pitch, 0, 2 * (size_t)h);
        if (ge_rotate_blit(src, dst, w, h)) {
            dbg_log("GE: blit failed, flag=0x%x\n", rot_flag);
            return -1;
        }
        int bad = mismatches(dst, w, h, cw, 0, 0);
        dbg_log("GE: flag=0x%x fix=%d mismatches=%d\n", rot_flag, fix_shift, bad);
        if (!bad) return 0;
        for (int dy = -1; dy <= 1; ++dy)
            for (int dx = -1; dx <= 1; ++dx)
                if ((dx || dy) && !mismatches(dst, w, h, cw, dx, dy))
                    dbg_log("GE: exact with shift dx=%d dy=%d\n", dx, dy);
    }
    return -1;
}

int ge_rotate_open(const struct ge_buf *src, const struct ge_buf *dst, int w, int h, int cw)
{
    const char *path = getenv("GE_LIB");
    int flags = RTLD_NOW | RTLD_LOCAL;
#ifdef RTLD_DEEPBIND
    flags |= RTLD_DEEPBIND;          /* driver.so carries its own hcge_* */
#endif
    if (path) lib = dlopen(path, flags);
    if (!lib) lib = dlopen("/mnt/sdcard/rootfs/usr/lib32/libge.so", flags);
    if (!lib) lib = dlopen("libge.so", flags);
    if (!lib) { dbg_log("GE: %s\n", dlerror()); return -1; }
    *(void **)&p_open = dlsym(lib, "hcge_open");
    *(void **)&p_close = dlsym(lib, "hcge_close");
    *(void **)&p_set_state = dlsym(lib, "hcge_set_state");
    *(void **)&p_blit = dlsym(lib, "hcge_blit");
    *(void **)&p_sync = dlsym(lib, "hcge_engine_sync");
    if (!p_open || !p_close || !p_set_state || !p_blit || !p_sync ||
        p_open(&ctx) || !ctx || self_test(src, dst, w, h, cw)) {
        ge_rotate_close();
        return -1;
    }
    return 0;
}

void ge_rotate_close(void)
{
    if (ctx && p_close) p_close(ctx);
    if (lib) dlclose(lib);
    ctx = lib = NULL;
}
