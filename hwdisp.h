/* sf3000-hwdisp — hardware display via driver.so + HCGE.
 * Wraps SF3000 HiChip Graphics Engine for rotation+scale+present in HW.
 * Falls back transparently if driver.so unavailable. */
#ifndef SF3000_HWDISP_H
#define SF3000_HWDISP_H

#include <stddef.h>
#include <stdint.h>

/* Initialize HW display backend. Returns 0 on success, -1 if unavailable
 * (caller falls back to software path). */
int  hwdisp_init(void);

/* True if HW path is active (init succeeded). */
int  hwdisp_active(void);
int  hwdisp_native_game_surface(void);

/* Set target output aspect for padding (default 0,0 = no pad, full stretch).
 * Driver scales source dims to panel; setting target aspect causes
 * hwdisp_present to copy source into a staging buffer padded with black
 * to match the target aspect, so driver's stretch becomes uniform.
 *
 * Typical: hwdisp_set_target_aspect(16, 9) for the SF3000 panel. Then a
 * 4:3 source ends up letter/pillar-boxed correctly. */
void hwdisp_set_target_aspect(int num, int den);

/* Filter mode (default 0 = HW bilinear via driver scale).
 * 1 = SW nearest upscale to driver native (1280x720) before send — driver
 *     does no further scaling, pixels stay sharp. Adds CPU cost. */
void hwdisp_set_filter(int nearest);

/* Present an RGB565 frame to the panel via HW.
 * src: RGB565 pixel buffer (16bpp)
 * w, h: source dimensions
 * pitch_bytes: source row stride in bytes
 * HW scales+rotates+presents on physical panel automatically. */
void hwdisp_present(const void *src, int w, int h, int pitch_bytes);

/* Present by writing straight to fb0 (display controller scales fb0 → panel).
 * Bypasses video_driver_disp_frame (hangs on R36SX, aborts on SF3000 panel-size).
 * Returns 1 if presented, 0 if fb0 unavailable. */
int hwdisp_present_direct(const void *src, int w, int h, int pitch_bytes);
int hwdisp_present_ui(const void *src, int w, int h, int pitch_bytes, int pw, int ph);

/* R36SX panel scale mode for disp_frame present: 0=integer, 1=aspect, 2=full. */
void hwdisp_set_panel_scale(int mode);

/* Present in an integer-sized viewport without a full-panel CPU scale.
 * Centers the native frame in a panel/N envelope and lets HCGE perform the
 * enlargement. Vertical scale is exact; horizontal scale can differ by under
 * one output pixel because the 854-wide panel is not divisible by 2 or 3. */
void hwdisp_present_integer(const void *src, int w, int h, int pitch_bytes);

/* Stock hardware fallback, takes a native game raster. */
void hwdisp_present_game_stock(const void *src, int w, int h, int pitch, int fit);
void hwdisp_leave_game(void);

/* Cleanup. Safe to call even if init failed. */
/* Edge-sharpen 0-10 via the driver's DIS enhance (whole panel). Cheap, HW. */
void hwdisp_set_sharpen(int level);

void hwdisp_deinit(void);

#endif
