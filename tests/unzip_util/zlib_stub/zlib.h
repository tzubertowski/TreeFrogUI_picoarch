/* Stand-in for zlib.h, used only by the mipsel run of run_unzip.sh because
 * the treefrog-mips-test image has no zlib for mipsel. Every inflate call
 * fails, so the deflate test is not built there; the stored-entry,
 * unsupported-method and entry-scan tests never reach inflate. */
#ifndef UNZIP_TEST_ZLIB_STUB_H
#define UNZIP_TEST_ZLIB_STUB_H

#define Z_OK 0
#define Z_STREAM_END 1
#define Z_NEED_DICT 2
#define Z_ERRNO (-1)
#define Z_STREAM_ERROR (-2)
#define Z_DATA_ERROR (-3)
#define Z_MEM_ERROR (-4)
#define Z_NO_FLUSH 0
#define MAX_WBITS 15

typedef struct z_stream_s {
	const unsigned char *next_in;
	unsigned avail_in;
	unsigned long total_in;
	unsigned char *next_out;
	unsigned avail_out;
	unsigned long total_out;
} z_stream;

static inline int inflateInit2(z_stream *s, int bits) { (void)s; (void)bits; return Z_STREAM_ERROR; }
static inline int inflate(z_stream *s, int flush) { (void)s; (void)flush; return Z_STREAM_ERROR; }
static inline int inflateEnd(z_stream *s) { (void)s; return Z_OK; }

#endif
