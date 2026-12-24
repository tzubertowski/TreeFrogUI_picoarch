/* SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Luis Gabriel da Costa Silva
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */

#ifndef TFGE_H
#define TFGE_H
#include <stdint.h>

/* Bumped whenever a structure or a signature below changes. */
#define TFGE_ABI 1
#define TFGE_API __attribute__((visibility("default")))

/* A pixel buffer the CPU (virt) and the GE (phys) can both reach. */
struct ge_buf {
  uint16_t *virt;
  uint32_t phys;
  int pitch; /* bytes */
};

/* Wall-clock microseconds, added up by tfge_blit(). */
struct ge_times {
  long flush, rotate, fill;
};

typedef void (*tfge_log_fn)(const char *fmt, ...);

TFGE_API int tfge_abi(void);
/* Opens the GE and proves on real pixels that it turns src (w x h) into dst
 * (h x w*lines) exactly, each turned line written `lines` times by as many
 * blits. cw: 1 clockwise, 0 counter-clockwise. log may be NULL. 0 = usable. */
TFGE_API int tfge_open(const struct ge_buf *src, const struct ge_buf *dst,
                       int w, int h, int lines, int cw, tfge_log_fn log);
/* times may be NULL. 0 = done. */
TFGE_API int tfge_blit(const struct ge_buf *src, const struct ge_buf *dst,
                       int w, int h, struct ge_times *times);
TFGE_API void tfge_close(void);
#endif
