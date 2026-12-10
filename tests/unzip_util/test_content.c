/* Host test for content.c: loads content from a scratch directory with
 * hostile patch files and path names. content.c is included directly because
 * the functions under test are static.
 *
 * Usage: test_content <case>   (run_content.sh runs every case in its own
 * process so that a crash in one does not hide the others) */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <libgen.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include "content.c"

void core_log_cb(enum retro_log_level level, const char *fmt, ...) {
	va_list ap;

	(void)level;
	fputs("  log: ", stderr);
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
}

static const char *exts[] = {"gba", NULL};

const char **core_extensions(void) { return exts; }

int unzip_tmp(FILE *zip, const char **extensions, char *filename, size_t len) {
	(void)zip; (void)extensions; (void)filename; (void)len;
	return -1;
}

static char base[64];

static void make_base(void) {
	snprintf(base, sizeof(base), "/tmp/pctest.XXXXXX");
	if (!mkdtemp(base)) {
		perror("mkdtemp");
		exit(2);
	}
}

static void remove_base(void) {
	char cmd[128];

	snprintf(cmd, sizeof(cmd), "rm -rf '%s'", base);
	if (system(cmd)) {}
}

static void write_file(const char *path, const void *data, size_t len) {
	FILE *f = fopen(path, "w");

	if (!f || (len && fwrite(data, 1, len, f) != len)) {
		perror(path);
		exit(2);
	}
	fclose(f);
}

static void make_dirs(const char *path) {
	char tmp[MAX_PATH * 2];
	char *p;

	snprintf(tmp, sizeof(tmp), "%s", path);
	for (p = tmp + 1; *p; p++) {
		if (*p == '/') {
			*p = 0;
			mkdir(tmp, 0755);
			*p = '/';
		}
	}
	mkdir(tmp, 0755);
}

/* A 16 byte ROM plus an IPS patch that sets byte 2 to 'X'. */
static const uint8_t ips[] = {'P', 'A', 'T', 'C', 'H', 0, 0, 2, 0, 1, 'X', 'E', 'O', 'F'};

static void write_rom_and_patch(void) {
	char path[MAX_PATH];

	snprintf(path, sizeof(path), "%s/game.gba", base);
	write_file(path, "0123456789abcdef", 16);
	snprintf(path, sizeof(path), "%s/game.ips", base);
	write_file(path, ips, sizeof(ips));
}

static int load_rom(void) {
	char path[MAX_PATH];
	struct content *c;
	struct retro_game_info info = {0};
	int ret;

	snprintf(path, sizeof(path), "%s/game.gba", base);
	c = content_init(path);
	ret = content_load_game_info(c, &info, false);
	if (ret || !info.data || info.size != 16) {
		fprintf(stderr, "  load returned %d, size %zu\n", ret, info.size);
		content_free(c);
		return 0;
	}
	content_free(c);
	return 1;
}

/* A valid patch followed by an empty one (a 0 byte file left by a failed
 * download, say): the second alloc_readfile() leaves patch_data alone, and
 * patch_data was freed at the top of the loop. */
static int test_patch_empty_second(void) {
	char path[MAX_PATH];

	make_base();
	write_rom_and_patch();
	snprintf(path, sizeof(path), "%s/game.ipsx", base);
	write_file(path, "", 0);
	return load_rom();
}

/* Same, but the second patch cannot be opened (a dangling symlink): the
 * error path of alloc_readfile() frees the stale pointer. */
static int test_patch_unreadable_second(void) {
	char path[MAX_PATH];

	make_base();
	write_rom_and_patch();
	snprintf(path, sizeof(path), "%s/game.ipsz", base);
	if (symlink("/nonexistent/target", path)) {
		perror("symlink");
		exit(2);
	}
	return load_rom();
}

/* scandir() failing must come back as an error. A directory that does not
 * exist is the portable way to make it fail; EMFILE, ENOMEM and, on 32-bit
 * builds without large file support, EOVERFLOW from readdir() on a file
 * system with 64-bit inode numbers do the same. */
static int test_patch_scandir_fails(void) {
	struct content *c = content_init("/nonexistent-pctest-dir/game.gba");
	uint8_t rom[16] = {0};
	void *out = NULL;
	size_t out_size = 0;
	int ret = content_patch(c, rom, sizeof(rom), &out, &out_size);

	content_free(c);
	return ret != 0 && !out;
}

static char *dirname_of(char *buf, size_t n, char ch) {
	memset(buf, ch, n);
	buf[n] = 0;
	return buf;
}

static int hasm3u_of(const char *path) {
	struct content *c = content_init(path);
	int ret = c->hasm3u;

	content_free(c);
	return ret;
}

static int long_path(size_t n1, size_t n2) {
	char a[300], b[300], path[MAX_PATH];

	snprintf(path, sizeof(path), "/%s/%s/game.gba", dirname_of(a, n1, 'a'), dirname_of(b, n2, 'b'));
	fprintf(stderr, "  path is %zu characters\n", strlen(path));
	return !hasm3u_of(path);
}

static int test_m3u_path_290(void) { return long_path(140, 140); }
static int test_m3u_path_500(void) { return long_path(200, 290); }

static int test_m3u_relative(void) { return !hasm3u_of("game.gba"); }
static int test_m3u_one_dir(void) { return !hasm3u_of("dir/game.gba"); }
static int test_m3u_root(void) { return !hasm3u_of("/game.gba"); }

/* Dir/Dir.m3u next to the game file is still found, also when the path is
 * longer than the 256 bytes the old buffers had. */
static int test_m3u_detected(void) {
	char d[MAX_PATH], path[MAX_PATH];
	char a[130], b[130];
	int ok = 1;

	make_base();

	snprintf(d, sizeof(d), "%s/Disc Game", base);
	make_dirs(d);
	snprintf(path, sizeof(path), "%s/Disc Game.m3u", d);
	write_file(path, "disc1.cue\n", 10);
	snprintf(path, sizeof(path), "%s/disc1.cue", d);
	if (!hasm3u_of(path)) {
		fprintf(stderr, "  short path: m3u not detected\n");
		ok = 0;
	}

	snprintf(d, sizeof(d), "%s/Other Game", base);
	make_dirs(d);
	snprintf(path, sizeof(path), "%s/disc1.cue", d);
	if (hasm3u_of(path)) {
		fprintf(stderr, "  no m3u present, but one was reported\n");
		ok = 0;
	}

	snprintf(d, sizeof(d), "%s/%s/%s", base, dirname_of(a, 120, 'a'), dirname_of(b, 120, 'b'));
	make_dirs(d);
	snprintf(path, sizeof(path), "%s/%s.m3u", d, b);
	write_file(path, "disc1.cue\n", 10);
	snprintf(path, sizeof(path), "%s/disc1.cue", d);
	fprintf(stderr, "  long path is %zu characters\n", strlen(path));
	if (!hasm3u_of(path)) {
		fprintf(stderr, "  long path: m3u not detected\n");
		ok = 0;
	}
	return ok;
}

static void on_alarm(int sig) {
	static const char msg[] = "  no result after 20 s\n";

	(void)sig;
	if (write(2, msg, sizeof(msg) - 1) < 0) {}
	_exit(3);
}

struct test_case {
	const char *name;
	int (*fn)(void);
};

static const struct test_case cases[] = {
	{"patch_empty_second", test_patch_empty_second},
	{"patch_unreadable_second", test_patch_unreadable_second},
	{"patch_scandir_fails", test_patch_scandir_fails},
	{"m3u_path_290", test_m3u_path_290},
	{"m3u_path_500", test_m3u_path_500},
	{"m3u_relative", test_m3u_relative},
	{"m3u_one_dir", test_m3u_one_dir},
	{"m3u_root", test_m3u_root},
	{"m3u_detected", test_m3u_detected},
};

int main(int argc, char **argv) {
	size_t i;

	if (argc != 2) {
		fprintf(stderr, "usage: %s <case>\n", argv[0]);
		return 2;
	}

	signal(SIGALRM, on_alarm);
	alarm(20);

	for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		if (!strcmp(argv[1], cases[i].name)) {
			int ok = cases[i].fn();

			if (base[0])
				remove_base();
			printf("%s: %s\n", cases[i].name, ok ? "PASS" : "FAIL");
			return ok ? 0 : 1;
		}
	}

	fprintf(stderr, "unknown case %s\n", argv[1]);
	return 2;
}
