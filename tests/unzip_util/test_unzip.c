/* Host test for unzip.c: feeds hand-built (and deliberately lying) zip data
 * to unzip() through tmpfile() and checks the bytes that come out.
 *
 * Usage: test_unzip <case>   (run_unzip.sh runs every case in its own
 * process so that a crash in one does not hide the others) */
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "main.h"
#include "unzip.h"

#ifndef UNZIP_TEST_NO_DEFLATE
#include "zlib.h"
#endif

void core_log_cb(enum retro_log_level level, const char *fmt, ...) {
	va_list ap;

	(void)level;
	fputs("  log: ", stderr);
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
}

static const char *exts[] = {"gba", NULL};

static void put16(uint8_t *p, uint32_t v) {
	p[0] = v & 0xff;
	p[1] = (v >> 8) & 0xff;
}

static void put32(uint8_t *p, uint32_t v) {
	put16(p, v & 0xffff);
	put16(p + 2, v >> 16);
}

/* One local file header + name + payload. The header fields are written as
 * given, so a test can make csize lie about the payload that follows. */
static FILE *make_zip(const char *name, unsigned method, uint32_t csize,
                      const void *payload, size_t payload_len) {
	uint8_t h[30] = {0};
	FILE *f = tmpfile();

	if (!f) {
		perror("tmpfile");
		exit(2);
	}

	h[0] = 'P'; h[1] = 'K'; h[2] = 3; h[3] = 4;
	put16(&h[4], 20);
	put16(&h[8], method);
	put32(&h[18], csize);
	put32(&h[22], csize);
	put16(&h[26], strlen(name));
	put16(&h[28], 0);

	if (fwrite(h, 1, sizeof(h), f) != sizeof(h) ||
	    fwrite(name, 1, strlen(name), f) != strlen(name) ||
	    (payload_len && fwrite(payload, 1, payload_len, f) != payload_len)) {
		perror("fwrite");
		exit(2);
	}
	rewind(f);
	return f;
}

static int check_dest(FILE *dest, const uint8_t *want, size_t len) {
	uint8_t *got = malloc(len + 1);
	size_t n;
	int ok;

	fflush(dest);
	rewind(dest);
	n = fread(got, 1, len + 1, dest);
	ok = n == len && !memcmp(got, want, len);
	if (!ok)
		fprintf(stderr, "  dest holds %zu bytes, expected %zu identical ones\n", n, len);
	free(got);
	return ok;
}

static uint8_t *pattern(size_t len) {
	uint8_t *p = malloc(len);
	size_t i;

	for (i = 0; i < len; i++)
		p[i] = (uint8_t)(i * 7 + (i >> 8));
	return p;
}

static int test_stored(size_t len) {
	uint8_t *data = pattern(len);
	FILE *zip = make_zip("game.gba", 0, len, data, len);
	FILE *dest = tmpfile();
	int ret = unzip(zip, exts, dest);
	int ok = ret == 0 && check_dest(dest, data, len);

	if (ret)
		fprintf(stderr, "  unzip() returned %d\n", ret);
	fclose(zip);
	fclose(dest);
	free(data);
	return ok;
}

static int test_stored_small(void) { return test_stored(100); }
static int test_stored_large(void) { return test_stored(150000); }

static int test_unsupported_method(void) {
	uint8_t data[64] = {0};
	FILE *zip = make_zip("game.gba", 12 /* bzip2 */, sizeof(data), data, sizeof(data));
	FILE *dest = tmpfile();
	int ret = unzip(zip, exts, dest);

	fclose(zip);
	fclose(dest);
	return ret != 0;
}

#ifndef UNZIP_TEST_NO_DEFLATE
static int test_deflate(void) {
	size_t len = 150000;
	uint8_t *data = pattern(len);
	uLongf clen = compressBound(len);
	uint8_t *comp = malloc(clen);
	z_stream s = {0};
	FILE *zip, *dest;
	int ret, ok;

	if (deflateInit2(&s, 6, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY) != Z_OK)
		return 0;
	s.next_in = data;
	s.avail_in = len;
	s.next_out = comp;
	s.avail_out = clen;
	if (deflate(&s, Z_FINISH) != Z_STREAM_END)
		return 0;
	clen = s.total_out;
	deflateEnd(&s);

	zip = make_zip("game.gba", 8, clen, comp, clen);
	dest = tmpfile();
	ret = unzip(zip, exts, dest);
	ok = ret == 0 && check_dest(dest, data, len);
	fclose(zip);
	fclose(dest);
	free(comp);
	free(data);
	return ok;
}
#endif

/* A first entry that does not match the extension list and claims a
 * compressed size of 0xFFFFFFE1: the same bytes as -31 in 32 bits, which is
 * exactly the size of this header plus its name. Where long is 32 bits the
 * skip over the "payload" becomes a seek 31 bytes back, onto the same
 * header, and the scan never ends. Where long is 64 bits it is a seek 4 GiB
 * forward, past the end of the file, and the scan stops. Either way the
 * correct answer is "no matching entry". */
static int test_huge_skip(void) {
	FILE *zip = make_zip("a", 0, 0xFFFFFFE1u, NULL, 0);
	FILE *dest = tmpfile();
	int ret = unzip(zip, exts, dest);

	fclose(zip);
	fclose(dest);
	return ret != 0;
}

static void on_alarm(int sig) {
	static const char msg[] = "  no result after 5 s: the entry scan never terminates\n";

	(void)sig;
	if (write(2, msg, sizeof(msg) - 1) < 0) {}
	_exit(3);
}

struct test_case {
	const char *name;
	int (*fn)(void);
};

static const struct test_case cases[] = {
#ifndef UNZIP_TEST_NO_DEFLATE
	{"deflate", test_deflate},
#endif
	{"stored_small", test_stored_small},
	{"stored_large", test_stored_large},
	{"unsupported_method", test_unsupported_method},
	{"huge_skip", test_huge_skip},
};

int main(int argc, char **argv) {
	size_t i;

	if (argc != 2) {
		fprintf(stderr, "usage: %s <case>\n", argv[0]);
		return 2;
	}

	signal(SIGALRM, on_alarm);
	alarm(5);

	for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		if (!strcmp(argv[1], cases[i].name)) {
			int ok = cases[i].fn();

			printf("%s: %s\n", cases[i].name, ok ? "PASS" : "FAIL");
			return ok ? 0 : 1;
		}
	}

	fprintf(stderr, "unknown case %s\n", argv[1]);
	return 2;
}
