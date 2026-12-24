/* Loads libtfge.so, which drives the GE. picoarch builds and runs without it:
 * ge_rotate_open() then fails and the caller keeps its CPU rotation. */
#include "ge_rotate.h"

#include <dlfcn.h>
#include <stddef.h>

extern void dbg_log(const char *fmt, ...);

struct ge_times ge_times;

static void *lib;
static __typeof__(tfge_abi) *p_abi;
static __typeof__(tfge_open) *p_open;
static __typeof__(tfge_blit) *p_blit;
static __typeof__(tfge_close) *p_close;

static int load(void) {
  if (lib)
    return 0;
  lib = dlopen("libtfge.so", RTLD_NOW | RTLD_LOCAL); /* LD_LIBRARY_PATH */
  if (!lib) {
    dbg_log("GE: %s\n", dlerror());
    return -1;
  }
  *(void **)&p_abi = dlsym(lib, "tfge_abi");
  *(void **)&p_open = dlsym(lib, "tfge_open");
  *(void **)&p_blit = dlsym(lib, "tfge_blit");
  *(void **)&p_close = dlsym(lib, "tfge_close");
  if (p_abi && p_open && p_blit && p_close && p_abi() == TFGE_ABI)
    return 0;
  dbg_log("GE: libtfge.so does not match this picoarch\n");
  dlclose(lib);
  lib = NULL;
  return -1;
}

int ge_rotate_open(const struct ge_buf *src, const struct ge_buf *dst, int w,
                   int h, int lines, int cw) {
  return load() ? -1 : p_open(src, dst, w, h, lines, cw, dbg_log);
}

int ge_rotate_blit(const struct ge_buf *src, const struct ge_buf *dst, int w,
                   int h) {
  return lib ? p_blit(src, dst, w, h, &ge_times) : -1;
}

void ge_rotate_close(void) {
  if (lib)
    p_close();
}
