#ifndef GE_ROTATE_H
#define GE_ROTATE_H
#include <stdint.h>

/* A pixel buffer the CPU (virt) and the GE (phys) can both reach. */
struct ge_buf { uint16_t *virt; uint32_t phys; int pitch; /* bytes */ };

/* Opens the GE and proves on real pixels that it rotates src (w x h) into dst
 * (h x w) exactly. cw: 1 clockwise, 0 counter-clockwise. 0 = usable. */
int ge_rotate_open(const struct ge_buf *src, const struct ge_buf *dst, int w, int h, int cw);
int ge_rotate_blit(const struct ge_buf *src, const struct ge_buf *dst, int w, int h);
void ge_rotate_close(void);
#endif
