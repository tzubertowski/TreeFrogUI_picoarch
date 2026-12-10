/* Host test for atomic_file.h. It includes the exact header picoarch's core.c
 * links, with the AF_* seam pointed at fault-injecting wrappers around the real
 * libc calls. Files live in a mkdtemp() directory, so the kernel does the
 * actual open/write/fsync/rename; only the failure points are synthetic.
 *
 * What it proves:
 *   - the new content replaces the old one, byte for byte, with no ".tmp" left;
 *   - short writes and EINTR are handled;
 *   - a failure at ANY step (open, write, fsync, close, rename) returns -1,
 *     keeps errno, leaves the old file untouched and removes the ".tmp";
 *   - a "power cut" at ANY step (the process stops dead, no cleanup runs) leaves
 *     the destination equal to the old content or the new content, never a mix;
 *   - a ".tmp" left by such a cut does not block the next save;
 *   - a really full file system (RLIMIT_FSIZE) behaves like the injected one.
 *
 * It cannot prove behaviour of a real SD card or FAT driver across a real power
 * cut. That needs the device. */

#include <errno.h>
#include <fcntl.h>
#include <setjmp.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>

static int op_count;     /* seam calls so far in the current save */
static int fail_at;      /* 1-based call to fail, 0 = none */
static int fail_errno;
static int crash_at;     /* 1-based call at which the process "dies", 0 = none */
static size_t write_chunk;   /* 0 = unlimited, else max bytes per write() */
static int eintr_once;       /* return EINTR on the first write() */
static int zero_write;       /* write() reports 0 bytes of progress */
static jmp_buf crash_env;

#define STEP()                                                              \
	do {                                                                    \
		op_count++;                                                         \
		if (crash_at && op_count == crash_at) longjmp(crash_env, 1);        \
		if (fail_at && op_count == fail_at) { errno = fail_errno; return -1; } \
	} while (0)

static int t_open(const char *p, int fl, int mode) { STEP(); return open(p, fl, mode); }
static ssize_t t_write(int fd, const void *b, size_t n)
{
	STEP();
	if (eintr_once) { eintr_once = 0; errno = EINTR; return -1; }
	if (zero_write) return 0;
	if (write_chunk && n > write_chunk) n = write_chunk;
	return write(fd, b, n);
}
static int t_fsync(int fd) { STEP(); return fsync(fd); }
static int t_close(int fd)
{
	/* A failing close() still releases the descriptor; do the same. */
	int r;
	op_count++;
	if (crash_at && op_count == crash_at) longjmp(crash_env, 1);
	r = close(fd);
	if (fail_at && op_count == fail_at) { errno = fail_errno; return -1; }
	return r;
}
static int t_rename(const char *a, const char *b) { STEP(); return rename(a, b); }
static int t_unlink(const char *p)
{
	/* Cleanup after a failure is not a failure point itself. */
	return unlink(p);
}

#define AF_OPEN t_open
#define AF_WRITE t_write
#define AF_FSYNC t_fsync
#define AF_CLOSE t_close
#define AF_RENAME t_rename
#define AF_UNLINK t_unlink
#include "../atomic_file.h"

static int failures, checks;
#define CHECK(c, ...)                                                       \
	do {                                                                    \
		checks++;                                                           \
		if (!(c)) {                                                         \
			failures++;                                                     \
			fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__);            \
			fprintf(stderr, __VA_ARGS__);                                   \
			fprintf(stderr, "\n");                                          \
		}                                                                   \
	} while (0)

static char dir[256], target[300], tmpname[320];

static void reset_plan(void)
{
	op_count = fail_at = fail_errno = crash_at = 0;
	write_chunk = 0;
	eintr_once = 0;
	zero_write = 0;
}

static void fill(unsigned char *b, size_t n, unsigned char seed)
{
	for (size_t i = 0; i < n; i++) b[i] = (unsigned char)(seed + i * 31u + (i >> 8));
}

static int put(const char *p, const unsigned char *b, size_t n)
{
	FILE *f = fopen(p, "wb");
	if (!f) return -1;
	size_t w = fwrite(b, 1, n, f);
	fclose(f);
	return w == n ? 0 : -1;
}

/* 0 = file equals b[0..n), 1 = differs, -1 = missing */
static int same(const char *p, const unsigned char *b, size_t n)
{
	struct stat st;
	if (stat(p, &st) != 0) return -1;
	if ((size_t)st.st_size != n) return 1;
	FILE *f = fopen(p, "rb");
	if (!f) return -1;
	unsigned char *x = malloc(n ? n : 1);
	size_t r = fread(x, 1, n, f);
	fclose(f);
	int d = (r != n) || (n && memcmp(x, b, n) != 0);
	free(x);
	return d;
}

static int exists(const char *p) { return access(p, F_OK) == 0; }

#define OLD_N 5000u
#define NEW_N 70001u   /* not a multiple of any chunk size used below */
static unsigned char oldb[OLD_N], newb[NEW_N];

static void fresh_old(void)
{
	unlink(tmpname);
	CHECK(put(target, oldb, OLD_N) == 0, "seed old file");
}

static void test_happy_path(void)
{
	reset_plan();
	fresh_old();
	CHECK(atomic_write_file(target, newb, NEW_N) == 0, "write ok");
	CHECK(same(target, newb, NEW_N) == 0, "new content in place");
	CHECK(!exists(tmpname), "no .tmp left");
	/* five seam calls: open, write (one shot), fsync, close, rename */
	CHECK(op_count == 5, "expected 5 seam calls, got %d", op_count);

	unlink(target);
	reset_plan();
	CHECK(atomic_write_file(target, newb, NEW_N) == 0, "create when target absent");
	CHECK(same(target, newb, NEW_N) == 0, "created content");
}

static void test_short_writes_and_eintr(void)
{
	reset_plan();
	fresh_old();
	write_chunk = 7;
	eintr_once = 1;
	CHECK(atomic_write_file(target, newb, NEW_N) == 0, "short writes + EINTR ok");
	CHECK(same(target, newb, NEW_N) == 0, "content exact after short writes");
	CHECK(!exists(tmpname), "no .tmp left");
}

static void test_failure_at_every_step(void)
{
	/* Learn how many seam calls a clean run makes, then fail each one. */
	reset_plan();
	fresh_old();
	write_chunk = 4096;
	CHECK(atomic_write_file(target, newb, NEW_N) == 0, "baseline");
	int total = op_count;
	CHECK(total > 5, "chunked run should make >5 calls, got %d", total);

	for (int k = 1; k <= total; k++) {
		reset_plan();
		fresh_old();
		write_chunk = 4096;
		fail_at = k;
		fail_errno = ENOSPC;
		errno = 0;
		int r = atomic_write_file(target, newb, NEW_N);
		CHECK(r == -1, "step %d: expected failure", k);
		CHECK(errno == ENOSPC, "step %d: errno %d, expected ENOSPC", k, errno);
		CHECK(same(target, oldb, OLD_N) == 0, "step %d: old file must be untouched", k);
		CHECK(!exists(tmpname), "step %d: .tmp must be removed", k);
	}
}

static void test_zero_progress_write(void)
{
	/* write() reporting 0 bytes for a non-empty request must fail, not spin. */
	reset_plan();
	fresh_old();
	zero_write = 1;
	alarm(20);   /* a spin would be killed by SIGALRM and fail the run */
	errno = 0;
	CHECK(atomic_write_file(target, newb, NEW_N) == -1 && errno == EIO, "zero progress -> EIO");
	alarm(0);
	CHECK(same(target, oldb, OLD_N) == 0, "old file untouched after zero-progress write");
	CHECK(!exists(tmpname), ".tmp removed after zero-progress write");
}

static void test_power_cut_at_every_step(void)
{
	reset_plan();
	fresh_old();
	write_chunk = 4096;
	CHECK(atomic_write_file(target, newb, NEW_N) == 0, "baseline");
	int total = op_count;

	int saw_old = 0, saw_new = 0;
	for (int k = 1; k <= total; k++) {
		reset_plan();
		fresh_old();
		write_chunk = 4096;
		crash_at = k;
		if (setjmp(crash_env) == 0) {
			atomic_write_file(target, newb, NEW_N);
			CHECK(0, "step %d: crash point not reached", k);
		}
		/* Process "died" at call k: no cleanup ran. */
		int o = same(target, oldb, OLD_N), n = same(target, newb, NEW_N);
		CHECK(o == 0 || n == 0, "step %d: target is neither old nor new content", k);
		saw_old += (o == 0);
		saw_new += (n == 0);

		/* Next boot: the save must still work with a stale .tmp around. */
		reset_plan();
		CHECK(atomic_write_file(target, newb, NEW_N) == 0, "step %d: recovery save", k);
		CHECK(same(target, newb, NEW_N) == 0, "step %d: recovery content", k);
		CHECK(!exists(tmpname), "step %d: .tmp cleared by recovery save", k);
	}
	/* Sanity: the cut BEFORE rename keeps old; the cut at/after rename is
	 * the only place new may appear (crash fires before the op runs, so only
	 * a cut after the last step could show new, and there is none here). */
	CHECK(saw_old == total && saw_new == 0,
	      "every pre-rename cut must keep old: old=%d new=%d total=%d", saw_old, saw_new, total);
}

static void test_stale_larger_tmp(void)
{
	reset_plan();
	fresh_old();
	/* A previous interrupted save left a LARGER tmp: O_TRUNC must drop the tail. */
	unsigned char *big = malloc(NEW_N * 2);
	fill(big, NEW_N * 2, 99);
	CHECK(put(tmpname, big, NEW_N * 2) == 0, "seed stale tmp");
	free(big);
	CHECK(atomic_write_file(target, newb, NEW_N) == 0, "save over stale tmp");
	CHECK(same(target, newb, NEW_N) == 0, "no stale tail in result");
}

static void test_open_failures(void)
{
	reset_plan();
	char bad[400];
	snprintf(bad, sizeof bad, "%s/missing_dir/state", dir);
	errno = 0;
	CHECK(atomic_write_file(bad, newb, 16) == -1 && errno == ENOENT, "missing dir -> ENOENT");

	char longp[ATOMIC_FILE_PATH_MAX + 64];
	memset(longp, 'a', sizeof longp - 1);
	longp[sizeof longp - 1] = 0;
	errno = 0;
	CHECK(atomic_write_file(longp, newb, 16) == -1 && errno == ENAMETOOLONG, "path too long -> ENAMETOOLONG");
}

static void test_real_full_file_system(void)
{
	/* RLIMIT_FSIZE makes the kernel refuse to grow the file past the limit:
	 * a real mid-write failure, without any seam. */
	struct rlimit old_rl, rl;
	if (getrlimit(RLIMIT_FSIZE, &old_rl) != 0) { fprintf(stderr, "skip: no RLIMIT_FSIZE\n"); return; }
	signal(SIGXFSZ, SIG_IGN);
	reset_plan();
	fresh_old();
	rl = old_rl;
	rl.rlim_cur = 8192;
	if (setrlimit(RLIMIT_FSIZE, &rl) != 0) { fprintf(stderr, "skip: setrlimit failed\n"); return; }
	errno = 0;
	int r = atomic_write_file(target, newb, NEW_N);
	int e = errno;
	setrlimit(RLIMIT_FSIZE, &old_rl);
	if (r == 0) {
		/* Some emulators (qemu-user) ignore the limit. Do not fake a pass. */
		fprintf(stderr, "skip: RLIMIT_FSIZE not enforced here\n");
		return;
	}
	CHECK(r == -1 && e == EFBIG, "expected EFBIG, got errno %d", e);
	CHECK(same(target, oldb, OLD_N) == 0, "old file untouched after real EFBIG");
	CHECK(!exists(tmpname), ".tmp removed after real EFBIG");
}

int main(void)
{
	snprintf(dir, sizeof dir, "%s/af_test_XXXXXX", getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp");
	if (!mkdtemp(dir)) { perror("mkdtemp"); return 2; }
	snprintf(target, sizeof target, "%s/game.st9", dir);
	snprintf(tmpname, sizeof tmpname, "%s.tmp", target);
	fill(oldb, OLD_N, 1);
	fill(newb, NEW_N, 200);

	test_happy_path();
	test_short_writes_and_eintr();
	test_failure_at_every_step();
	test_zero_progress_write();
	test_power_cut_at_every_step();
	test_stale_larger_tmp();
	test_open_failures();
	test_real_full_file_system();

	unlink(target);
	unlink(tmpname);
	rmdir(dir);
	printf("atomic_file: %d checks, %d failures\n", checks, failures);
	return failures ? 1 : 0;
}
