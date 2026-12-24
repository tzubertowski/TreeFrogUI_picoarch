#ifndef GE_ROTATE_H
#define GE_ROTATE_H
#include "tfge.h" /* struct ge_buf, struct ge_times */

/* Added up by ge_rotate_blit(). */
extern struct ge_times ge_times;

/* See tfge_open() and tfge_blit() in tfge.h. 0 = success. */
int ge_rotate_open(const struct ge_buf *src, const struct ge_buf *dst, int w,
                   int h, int lines, int cw);
int ge_rotate_blit(const struct ge_buf *src, const struct ge_buf *dst, int w,
                   int h);
void ge_rotate_close(void);
#endif
