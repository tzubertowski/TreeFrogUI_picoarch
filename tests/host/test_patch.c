/* Host-side test for patch.c (IPS and BPS ROM patches).
 *
 * Valid patches must still apply. Truncated or hostile patches must be
 * rejected without touching memory outside the buffers. The old code often
 * rejected a hostile patch after writing past a buffer, so these checks only
 * mean something with the sanitizers: tests/host/run.sh builds with
 * -fsanitize=address,undefined by default (SAN=0 turns that off) and they
 * report any overrun. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "patch.h"

static int failures;

#define CHECK(cond, msg) do { \
	if (!(cond)) { printf("FAIL: %s\n", msg); failures++; } \
	else printf("ok:   %s\n", msg); \
} while (0)

/* ---- tiny builders ---- */

struct buf { uint8_t d[512]; size_t n; };

static void put(struct buf *b, const void *p, size_t n) { memcpy(b->d + b->n, p, n); b->n += n; }
static void put8(struct buf *b, unsigned v) { b->d[b->n++] = (uint8_t)v; }

/* BPS variable-length number. */
static void put_vlq(struct buf *b, uint64_t v) {
	for (;;) {
		uint8_t x = v & 0x7f;
		v >>= 7;
		if (!v) { b->d[b->n++] = 0x80 | x; return; }
		b->d[b->n++] = x;
		v--;
	}
}

static uint32_t crc32_of(const uint8_t *buf, size_t len) {
	uint32_t h = 0xffffffffu;
	while (len--) {
		h ^= *buf++;
		for (int k = 0; k < 8; k++)
			h = (h & 1) ? (h >> 1) ^ 0xEDB88320u : h >> 1;
	}
	return ~h;
}

static void put_le32(struct buf *b, uint32_t v) {
	for (int k = 0; k < 32; k += 8) put8(b, v >> k);
}

/* Appends the three CRC32 fields. `target` may be NULL for a bogus value. */
static void bps_footer(struct buf *b, const uint8_t *src, size_t src_n,
                       const uint8_t *target, size_t target_n) {
	put_le32(b, crc32_of(src, src_n));
	put_le32(b, target ? crc32_of(target, target_n) : 0);
	put_le32(b, crc32_of(b->d, b->n));
}

/* Runs patch() on heap copies sized exactly, so ASAN sees any overrun. */
static int apply(const uint8_t *in, size_t in_n, const struct buf *p,
                 uint8_t **out, size_t *out_n) {
	uint8_t *in_copy = malloc(in_n ? in_n : 1);
	uint8_t *p_copy = malloc(p->n);
	void *res = NULL;
	size_t res_n = 0;
	int ret;

	memcpy(in_copy, in, in_n);
	memcpy(p_copy, p->d, p->n);
	ret = patch(in_copy, in_n, p_copy, p->n, &res, &res_n);
	*out = res;
	*out_n = res_n;
	free(in_copy);
	free(p_copy);
	return ret;
}

static void reject(const char *name, const uint8_t *in, size_t in_n, const struct buf *p) {
	uint8_t *out = NULL;
	size_t out_n = 0;
	char msg[96];

	int ret = apply(in, in_n, p, &out, &out_n);
	snprintf(msg, sizeof msg, "%s is rejected", name);
	CHECK(ret != 0 && out == NULL, msg);
	free(out);
}

/* ---- vectors ----
 *
 * Patch bytes and expected outputs written as hex. They were made with a
 * separate applier written from the IPS and BPS format descriptions (CRC32
 * from zlib), not with patch.c. "want" NULL means the patch must be rejected.
 * The BPS ones use source 0123456789ABCDEF; the IPS ones use bytes 00 to 07.
 * Copy offsets are relative to the previous copy, so "from offset 0" and
 * "ends exactly at the end" sit on both limits of the input. The CRC of the
 * "first unwritten byte" patch is the one of the output a decoder without the
 * bounds check would write ("Q1"), so only the check can reject it. */
static const struct {
	const char *name;
	const char *in;
	const char *patch;
	const char *want;
} vectors[] = {
	{ "BPS SourceCopy from offset 0, whole source",
	  "30 31 32 33 34 35 36 37 38 39 41 42 43 44 45 46",
	  "42 50 53 31 90 90 80 be 80 b5 37 3c 98 b5 37 3c "
	  "98 c4 af 7b 3f",
	  "30 31 32 33 34 35 36 37 38 39 41 42 43 44 45 46" },
	{ "BPS SourceCopy ends exactly at the end of the source",
	  "30 31 32 33 34 35 36 37 38 39 41 42 43 44 45 46",
	  "42 50 53 31 90 84 80 8e 98 b5 37 3c 98 36 52 c7 "
	  "cd 05 96 37 12",
	  "43 44 45 46" },
	{ "BPS SourceCopy of the last byte",
	  "30 31 32 33 34 35 36 37 38 39 41 42 43 44 45 46",
	  "42 50 53 31 90 81 80 82 9e b5 37 3c 98 28 0b bd "
	  "4d de 5f 71 08",
	  "46" },
	{ "BPS SourceCopy with a negative relative offset",
	  "30 31 32 33 34 35 36 37 38 39 41 42 43 44 45 46",
	  "42 50 53 31 90 90 80 9e 90 9e a1 b5 37 3c 98 b8 "
	  "49 d7 69 79 d9 eb 32",
	  "38 39 41 42 43 44 45 46 30 31 32 33 34 35 36 37" },
	{ "BPS TargetCopy repeats one byte (overlapping)",
	  "30 31 32 33 34 35 36 37 38 39 41 42 43 44 45 46",
	  "42 50 53 31 90 8a 80 81 5a a3 80 b5 37 3c 98 87 "
	  "59 44 38 a3 55 0d 41",
	  "5a 5a 5a 5a 5a 5a 5a 5a 5a 5a" },
	{ "BPS TargetCopy repeats a pair (overlapping)",
	  "30 31 32 33 34 35 36 37 38 39 41 42 43 44 45 46",
	  "42 50 53 31 90 88 80 85 41 42 97 80 b5 37 3c 98 "
	  "a4 93 b0 94 33 cc 90 44",
	  "41 42 41 42 41 42 41 42" },
	{ "BPS TargetCopy with a negative relative offset",
	  "30 31 32 33 34 35 36 37 38 39 41 42 43 44 45 46",
	  "42 50 53 31 90 86 80 85 41 42 87 80 87 83 b5 37 "
	  "3c 98 34 49 d7 c4 0d 21 ba dd",
	  "41 42 41 42 42 41" },
	{ "BPS TargetCopy from the last written byte",
	  "30 31 32 33 34 35 36 37 38 39 41 42 43 44 45 46",
	  "42 50 53 31 90 85 80 85 58 59 8b 82 b5 37 3c 98 "
	  "4d 29 e7 62 f3 8a 06 75",
	  "58 59 59 59 59" },
	{ "BPS SourceCopy starting at the end of the source",
	  "30 31 32 33 34 35 36 37 38 39 41 42 43 44 45 46",
	  "42 50 53 31 90 81 80 82 a0 b5 37 3c 98 ef be ad "
	  "de 75 7e 49 e5",
	  NULL },
	{ "BPS SourceCopy one byte past the end of the source",
	  "30 31 32 33 34 35 36 37 38 39 41 42 43 44 45 46",
	  "42 50 53 31 90 84 80 8e 9a b5 37 3c 98 ef be ad "
	  "de a7 a3 c9 dc",
	  NULL },
	{ "BPS TargetCopy starting at the first unwritten byte",
	  "30 31 32 33 34 35 36 37 38 39 41 42 43 44 45 46",
	  "42 50 53 31 90 82 80 81 51 83 82 b5 37 3c 98 d0 "
	  "7e a7 b3 7e 7a 3f 54",
	  NULL },
	{ "IPS record ends exactly at the end of the input",
	  "00 01 02 03 04 05 06 07",
	  "50 41 54 43 48 00 00 04 00 04 57 58 59 5a 45 4f "
	  "46",
	  "00 01 02 03 57 58 59 5a" },
	{ "IPS record straddles the truncated size, another follows",
	  "00 01 02 03 04 05 06 07",
	  "50 41 54 43 48 00 00 02 00 06 57 58 59 5a 31 32 "
	  "00 00 00 00 01 51 45 4f 46 00 00 04",
	  "51 01 57 58" },
	{ "IPS record wholly past the truncated size, another follows",
	  "00 01 02 03 04 05 06 07",
	  "50 41 54 43 48 00 00 06 00 04 57 58 59 5a 00 00 "
	  "00 00 01 51 45 4f 46 00 00 04",
	  "51 01 02 03" },
	{ "IPS RLE straddles the truncated size, another follows",
	  "00 01 02 03 04 05 06 07",
	  "50 41 54 43 48 00 00 02 00 00 00 09 55 00 00 00 "
	  "00 01 51 45 4f 46 00 00 04",
	  "51 01 55 55" },
	{ "IPS truncation larger than the input zero-fills",
	  "00 01 02 03 04 05 06 07",
	  "50 41 54 43 48 00 00 00 00 01 51 45 4f 46 00 00 "
	  "0c",
	  "51 01 02 03 04 05 06 07 00 00 00 00" },
	{ "IPS truncation smaller than the input cuts it",
	  "00 01 02 03 04 05 06 07",
	  "50 41 54 43 48 45 4f 46 00 00 05",
	  "00 01 02 03 04" },
};

static int nibble(char c) { return c <= '9' ? c - '0' : c - 'a' + 10; }

/* Parses "0a 1b ..." (lower case pairs, single spaces) into out. */
static size_t unhex(const char *hex, uint8_t *out)
{
	size_t n = 0;

	while (*hex) {
		if (*hex == ' ') { hex++; continue; }
		out[n++] = (uint8_t)(nibble(hex[0]) << 4 | nibble(hex[1]));
		hex += 2;
	}
	return n;
}

static void run_vectors(void)
{
	for (size_t i = 0; i < sizeof vectors / sizeof vectors[0]; i++) {
		uint8_t in[64], want[64], *out = NULL;
		size_t in_n = unhex(vectors[i].in, in), out_n = 0;
		struct buf p = { {0}, 0 };
		char msg[96];
		int ret;

		p.n = unhex(vectors[i].patch, p.d);
		ret = apply(in, in_n, &p, &out, &out_n);
		if (vectors[i].want) {
			size_t want_n = unhex(vectors[i].want, want);

			snprintf(msg, sizeof msg, "%s applies", vectors[i].name);
			CHECK(ret == 0 && out_n == want_n && !memcmp(out, want, want_n), msg);
		} else {
			snprintf(msg, sizeof msg, "%s is rejected", vectors[i].name);
			CHECK(ret != 0 && out == NULL, msg);
		}
		free(out);
	}
}

int main(void)
{
	const uint8_t src[] = "ABCD";
	uint8_t *out;
	size_t out_n;
	struct buf p;

	/* ---- valid IPS ---- */
	memset(&p, 0, sizeof p);
	put(&p, "PATCH", 5);
	put(&p, "\x00\x00\x01\x00\x02XY", 7);   /* offset 1, 2 literal bytes */
	put(&p, "EOF", 3);
	CHECK(apply(src, 4, &p, &out, &out_n) == 0 && out_n == 4 && !memcmp(out, "AXYD", 4),
	      "IPS literal record applies");
	free(out);

	memset(&p, 0, sizeof p);
	put(&p, "PATCH", 5);
	put(&p, "\x00\x00\x00\x00\x00\x00\x03Z", 8);   /* offset 0, RLE 3 x 'Z' */
	put(&p, "EOF", 3);
	CHECK(apply(src, 4, &p, &out, &out_n) == 0 && out_n == 4 && !memcmp(out, "ZZZD", 4),
	      "IPS RLE record applies");
	free(out);

	memset(&p, 0, sizeof p);
	put(&p, "PATCH", 5);
	put(&p, "\x00\x00\x06\x00\x02QR", 7);   /* offset 6: grows the file */
	put(&p, "EOF", 3);
	CHECK(apply(src, 4, &p, &out, &out_n) == 0 && out_n == 8 && !memcmp(out + 6, "QR", 2),
	      "IPS record past the end grows the output");
	free(out);

	/* ---- valid BPS: "ABCD" -> "ABXD" ---- */
	{
		const uint8_t target[] = "ABXD";
		memset(&p, 0, sizeof p);
		put(&p, "BPS1", 4);
		put_vlq(&p, 4);                 /* source size */
		put_vlq(&p, 4);                 /* target size */
		put_vlq(&p, 0);                 /* metadata size */
		put_vlq(&p, ((2 - 1) << 2) | 0);   /* SourceRead 2 */
		put_vlq(&p, ((1 - 1) << 2) | 1);   /* TargetRead 1 */
		put8(&p, 'X');
		put_vlq(&p, ((1 - 1) << 2) | 0);   /* SourceRead 1 */
		bps_footer(&p, src, 4, target, 4);
		CHECK(apply(src, 4, &p, &out, &out_n) == 0 && out_n == 4 && !memcmp(out, target, 4),
		      "BPS patch applies");
		free(out);
	}

	/* ---- hostile / truncated BPS ---- */
	memset(&p, 0, sizeof p);
	put(&p, "BPS1", 4);
	put_vlq(&p, 4);
	put_vlq(&p, 4);
	put_vlq(&p, 0);
	put_vlq(&p, ((100 - 1) << 2) | 0);     /* SourceRead 100 into a 4 byte target */
	bps_footer(&p, src, 4, NULL, 0);
	reject("BPS SourceRead longer than the target", src, 4, &p);

	memset(&p, 0, sizeof p);
	put(&p, "BPS1", 4);
	put_vlq(&p, 4);
	put_vlq(&p, 8);                         /* target is bigger than the source */
	put_vlq(&p, 0);
	put_vlq(&p, ((8 - 1) << 2) | 0);       /* SourceRead 8 from a 4 byte source */
	bps_footer(&p, src, 4, NULL, 0);
	reject("BPS SourceRead past the end of the source", src, 4, &p);

	memset(&p, 0, sizeof p);
	put(&p, "BPS1", 4);
	put_vlq(&p, 4);
	put_vlq(&p, 4);
	put_vlq(&p, 0);
	put_vlq(&p, ((4 - 1) << 2) | 1);       /* TargetRead 4, but no data follows */
	bps_footer(&p, src, 4, NULL, 0);
	reject("BPS TargetRead past the end of the patch", src, 4, &p);

	memset(&p, 0, sizeof p);
	put(&p, "BPS1", 4);
	put_vlq(&p, 4);
	put_vlq(&p, 4);
	put_vlq(&p, 0);
	put_vlq(&p, ((4 - 1) << 2) | 2);       /* SourceCopy 4 ... */
	put_vlq(&p, (1000 << 1) | 1);          /* ... from 1000 bytes before the start */
	bps_footer(&p, src, 4, NULL, 0);
	reject("BPS SourceCopy with a negative offset", src, 4, &p);

	memset(&p, 0, sizeof p);
	put(&p, "BPS1", 4);
	put_vlq(&p, 4);
	put_vlq(&p, 4);
	put_vlq(&p, 0);
	put_vlq(&p, ((4 - 1) << 2) | 3);       /* TargetCopy 4 from the output ... */
	put_vlq(&p, 1000 << 1);                /* ... 1000 bytes ahead of it */
	bps_footer(&p, src, 4, NULL, 0);
	reject("BPS TargetCopy beyond what was written", src, 4, &p);

	memset(&p, 0, sizeof p);
	put(&p, "BPS1", 4);
	put_vlq(&p, 4);
	put_vlq(&p, 4);
	put_vlq(&p, 100000);                   /* metadata longer than the patch */
	bps_footer(&p, src, 4, NULL, 0);
	reject("BPS metadata longer than the patch", src, 4, &p);

	memset(&p, 0, sizeof p);
	put(&p, "BPS1", 4);
	for (int k = 0; k < 20; k++) put8(&p, 0x01);   /* number that never ends */
	reject("BPS number without a terminator", src, 4, &p);

	/* ---- hostile / truncated IPS ---- */
	memset(&p, 0, sizeof p);
	put(&p, "PATCH", 5);
	put(&p, "\x00\x00\x00\xff\xff", 5);    /* literal record claiming 65535 bytes */
	put(&p, "EOF", 3);
	reject("IPS record longer than the patch", src, 4, &p);

	memset(&p, 0, sizeof p);
	put(&p, "PATCH", 5);
	put(&p, "\x00\x00\x00\x00\x00\x00\x03", 7);   /* RLE with no value byte */
	reject("IPS RLE without its value byte", src, 4, &p);

	run_vectors();

	printf("%s\n", failures ? "FAILED" : "PASSED");
	return failures ? 1 : 0;
}
