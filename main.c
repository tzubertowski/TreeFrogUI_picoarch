// #include <png.h>
#include <stdarg.h>
#include <signal.h>
#include <ucontext.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <time.h>
#include <dirent.h>
#include <malloc.h>
#include <dlfcn.h>

#define FROGUI_CORE "/mnt/sdcard/cubegm/cores/frogui_libretro.so"
#define PICOARCH_BIN    "/mnt/sdcard/cubegm/picoarch"
#define PICOARCH_HI_BIN "/mnt/sdcard/cubegm/picoarch_hi"

/* gpsp (GBA) and pcsx_rearmed (PS1) dynarecs need the low 512MB of address space
 * free for their fixed memory maps — run them via the high-linked picoarch_hi
 * (text @0x20000000). Everything else uses the normal picoarch. */
static const char *picoarch_for_core(const char *core) {
	if (core && (strstr(core, "gpsp") || strstr(core, "pcsx") || strstr(core, "ps1")))
		if (access(PICOARCH_HI_BIN, F_OK) == 0)   /* vfat has no exec bit → F_OK */
			return PICOARCH_HI_BIN;
	return PICOARCH_BIN;
}
#define LAUNCH_FILE "/tmp/frogui_launch.txt"
#include "core.h"
#include "config.h"
#include "content.h"
#include "frogui_settings.h"
#include "libpicofe/config_file.h"
#include "libpicofe/input.h"
#include "main.h"
#include "menu.h"
#include "overrides.h"
#include "plat.h"
#include "util.h"

#ifdef MMENU
#include <mmenu.h>
#include <SDL/SDL.h>
void* mmenu = NULL;
char save_template_path[MAX_PATH];
#endif

bool should_quit = false;
unsigned current_audio_buffer_size;
char core_name[MAX_PATH];
int config_override = 0;
int config_game_filter = 0;
int g_debug_frame = 0;
static int g_stock_battery = 1; /* SF3000 cubevol indicator; harmless elsewhere */
static int g_battery_indicator = 1; /* "battery_indicator" setting: 0 hides the indicator in menus */
static int g_battery_warn = 0;      /* "battery_warn" setting: in-game low-battery warning at <= N%, 0 = off */
static int g_battery_warn_shown;    /* stock glyph currently revealed by the warning */
static int content_restart_requested;
static char restart_core_path[MAX_PATH];
static char restart_content_path[MAX_PATH];

static int memory_profile_enabled;
static const char *memory_profile_path;

static long proc_kb(const char *path, const char *key)
{
	FILE *f = fopen(path, "r");
	char line[128];
	char field[128];
	long value = -1;
	if (!f) return value;
	while (fgets(line, sizeof(line), f)) {
		if (sscanf(line, "%127[^:]: %ld", field, &value) == 2 && !strcmp(field, key))
			break;
		value = -1;
	}
	fclose(f);
	return value;
}

void memory_profile(const char *phase)
{
	if (!memory_profile_enabled) return;
	FILE *f = fopen(memory_profile_path, "a");
	if (!f) return;
	struct mallinfo mi = mallinfo();
	fprintf(f, "phase=%s mem_total_kb=%ld mem_available_kb=%ld mem_free_kb=%ld "
	           "cached_kb=%ld sreclaimable_kb=%ld shmem_kb=%ld rss_kb=%ld data_kb=%ld "
	           "heap_used_kb=%d heap_free_kb=%d heap_arena_kb=%d mmap_kb=%d\n",
	        phase,
	        proc_kb("/proc/meminfo", "MemTotal"),
	        proc_kb("/proc/meminfo", "MemAvailable"),
	        proc_kb("/proc/meminfo", "MemFree"),
	        proc_kb("/proc/meminfo", "Cached"),
	        proc_kb("/proc/meminfo", "SReclaimable"),
	        proc_kb("/proc/meminfo", "Shmem"),
	        proc_kb("/proc/self/status", "VmRSS"),
	        proc_kb("/proc/self/status", "VmData"),
	        mi.uordblks / 1024, mi.fordblks / 1024,
	        mi.arena / 1024, mi.hblkhd / 1024);
	fclose(f);
}

#ifdef PLATFORM_SF3000
static void j2me_process_snapshot(void)
{
	DIR *dir = opendir("/proc");
	struct dirent *entry;
	FILE *out;
	if (!dir) return;
	out = fopen("/mnt/sdcard/cubegm/logs/j2me_processes.log", "w");
	if (!out) { closedir(dir); return; }
	while ((entry = readdir(dir))) {
		char status[64], cmdline[256] = "";
		FILE *cmd;
		size_t n;
		if (entry->d_name[0] < '0' || entry->d_name[0] > '9') continue;
		snprintf(status, sizeof(status), "/proc/%s/status", entry->d_name);
		snprintf(cmdline, sizeof(cmdline), "/proc/%s/cmdline", entry->d_name);
		cmd = fopen(cmdline, "r");
		n = cmd ? fread(cmdline, 1, sizeof(cmdline) - 1, cmd) : 0;
		if (cmd) fclose(cmd);
		cmdline[n] = 0;
		for (size_t i = 0; i < n; i++) if (!cmdline[i]) cmdline[i] = ' ';
		fprintf(out, "pid=%s rss_kb=%ld data_kb=%ld vm_kb=%ld cmd=%s\n",
		        entry->d_name, proc_kb(status, "VmRSS"), proc_kb(status, "VmData"),
		        proc_kb(status, "VmSize"), cmdline);
	}
	fclose(out);
	closedir(dir);
}

/* FrogUI owns the nearest/bilinear filter choice (single setting, applies to
 * every game).  Picoarch reads /mnt/sdcard/frogui/settings.txt at startup and
 * overrides scale_filter accordingly.  No in-game menu option to change.
 * The file is parsed through the ONE shared helper (frogui_settings.h) -
 * main.c, plat_sdl.c and menu.c all read FrogUI settings through it, so the
 * parsing cannot drift between consumers. */
#define LAST_GAME_FILE       "/mnt/sdcard/picoarch/last_game.txt"
/* Two independent settings (were one "auto_resume" toggle):
 *  - g_quick_resume: boot behavior — skip FrogUI and jump straight into the
 *    last-played game on power-on. Settings key stays "auto_resume" for
 *    upgrade compat (same behavior as before the split).
 *  - g_autosave_autoload: save-state behavior — auto-load the last auto-save
 *    on ANY game launch (quick-resume boot OR manual pick from FrogUI), and
 *    keep auto-saving on pause/quit. New key, defaults off. */
static int g_quick_resume = 0;
static int g_autosave_autoload = 0;
static int g_brightness = -1;   /* parsed from settings; -1 = absent */
/* Apply the FrogUI brightness setting to /dev/backlight. The display driver
 * resets the backlight to default when it re-inits on each game launch, and
 * only FrogUI (the frontend) re-applied it — so games ran at default brightness.
 * Applied on the GAME path only (FrogUI does its own, after its cubevol restart).
 * Formula must match FrogUI's cube_set_backlight exactly so frontend and game agree. */
static void apply_brightness(int level) {
	if (level < 0)   level = 0;
	if (level > 100) level = 100;
	int out = (level < 43) ? (level + 23) : (level * level / 43 + 23);
	if (out > 255) out = 255;
	int fd = open("/dev/backlight", O_RDWR);
	if (fd < 0) { DBG("DBG apply_brightness: /dev/backlight open fail errno=%d\n", errno); return; }
	if (write(fd, &out, sizeof(int)) != sizeof(int))
		DBG("DBG apply_brightness: write fail errno=%d\n", errno);
	close(fd);
	DBG("DBG apply_brightness: level=%d -> %d\n", level, out);
}
static void load_frogui_settings(void) {
	/* filter: FrogUI's choice is only the DEFAULT: if this game has its own
	 * config that sets scale_filter (config_game_filter), its in-menu Filter
	 * choice wins, so don't clobber it here.  A sparse game config written by
	 * FrogUI has no scale_filter key and must not freeze the filter.
	 * sharp has no FrogUI keyword — per-game only. */
	if (!config_game_filter) {
		if (frogui_setting_is("filter", "bilinear"))     scale_filter = SCALE_FILTER_BILINEAR;
		else if (frogui_setting_is("filter", "nearest")) scale_filter = SCALE_FILTER_NEAREST;
	}
	DBG("DBG load_frogui_settings: filter override=%d → scale_filter=%d\n",
	        config_override, scale_filter);
	g_quick_resume     = frogui_setting_is("auto_resume", "on");
	g_autosave_autoload = frogui_setting_is("autosave_autoload", "on");
	g_stock_battery    = !frogui_setting_is("stock_battery", "off");
	g_battery_indicator = !frogui_setting_is("battery_indicator", "off");
	g_battery_warn     = frogui_setting_int("battery_warn", 0);
	if (g_battery_warn < 0) g_battery_warn = 0;
	if (g_battery_warn > 100) g_battery_warn = 100;
	g_brightness       = frogui_setting_int("brightness", -1);   /* applied on game path only */
	DBG("DBG load_frogui_settings: quick_resume=%d autosave_autoload=%d stock_battery=%d battery_indicator=%d battery_warn=%d\n",
	        g_quick_resume, g_autosave_autoload, g_stock_battery, g_battery_indicator, g_battery_warn);
}
static int read_last_game(char *core, size_t cs, char *rom, size_t rs) {
	FILE *f = fopen(LAST_GAME_FILE, "r");
	if (!f) { DBG("DBG read_last_game: file missing (good)\n"); return 0; }
	core[0] = rom[0] = 0;
	if (fgets(core, cs, f)) core[strcspn(core, "\r\n")] = 0;
	if (fgets(rom,  rs, f)) rom[strcspn(rom, "\r\n")]   = 0;
	fclose(f);
	DBG("DBG read_last_game: core=%s rom=%s\n", core, rom);
	return (core[0] && rom[0]);
}
static void write_last_game(const char *core, const char *rom) {
	FILE *f = fopen(LAST_GAME_FILE, "w");
	if (!f) return;
	fprintf(f, "%s\n%s\n", core, rom);
	fflush(f); fsync(fileno(f));
	fclose(f);
	sync();
}
static void clear_last_game(void) {
	int r = unlink(LAST_GAME_FILE);
	DBG("DBG clear_last_game: unlink ret=%d errno=%d\n", r, errno);
	sync();
}
#endif

void dbg_log(const char *fmt, ...) {
	/* Diagnostics are opt-in: pre-create log.txt on the card. */
	static int enabled = -1;
	static FILE *lf = NULL;
	static unsigned log_lines;
	if (enabled == -1) {
		if (access("/mnt/sdcard/log.txt", F_OK) == 0) {
			mkdir("/mnt/sdcard/logs", 0777);
			lf = fopen("/mnt/sdcard/logs/picoarch.log", "a");
		}
		enabled = (lf != NULL) ? 1 : 0;
	}
	if (!enabled || !lf) return;
	va_list ap;
	va_start(ap, fmt);
	vfprintf(lf, fmt, ap);
	va_end(ap);
	fflush(lf);
	/* Keep diagnostics durable without forcing an SD sync for every frame. */
	if ((++log_lines & 31u) == 0) fsync(fileno(lf));
}

void core_log_cb(enum retro_log_level level, const char *fmt, ...) {
    static int enabled = -1;
    static FILE *lf = NULL;
    static unsigned log_lines;

    if (enabled == -1) {
		if (access("/mnt/sdcard/log.txt", F_OK) == 0)
			lf = fopen("/mnt/sdcard/logs/cores.log", "a");
		enabled = (lf != NULL) ? 1 : 0;
    }

    if (!enabled || !lf) return;

    char buffer[500];
    va_list args;
    va_start(args, fmt);
    vsnprintf(buffer, sizeof(buffer), fmt, args);
    va_end(args);

    const char *level_str = "";
    switch (level) {
        case RETRO_LOG_DEBUG: level_str = "DEBUG"; break;
        case RETRO_LOG_INFO: level_str = "INFO"; break;
        case RETRO_LOG_WARN: level_str = "WARN"; break;
        case RETRO_LOG_ERROR: level_str = "ERROR"; break;
        default: break;
    }
    
    fprintf(lf, "[CORE][%s] %s", level_str, buffer);
	fflush(lf);
    if ((++log_lines & 31u) == 0) fsync(fileno(lf));
}

static void sig_hex(char *b, int *n, unsigned long v) {
	b[(*n)++] = '0'; b[(*n)++] = 'x';
	for (int i = 28; i >= 0; i -= 4) {
		int d = (v >> i) & 0xf;
		b[(*n)++] = d < 10 ? ('0' + d) : ('a' + d - 10);
	}
}

static void sigsegv_handler(int sig, siginfo_t *si, void *ucv) {
	/* async-signal-safe: write() + manual formatting only */
	char buf[160];
	int n = 0;
	buf[n++] = 'S'; buf[n++] = 'I'; buf[n++] = 'G'; buf[n++] = '=';
	if (sig >= 10) buf[n++] = '0' + sig / 10;
	buf[n++] = '0' + sig % 10;
	buf[n++] = ' '; buf[n++] = 'f';
	int f = g_debug_frame;
	if (f >= 1000) buf[n++] = '0' + f / 1000;
	if (f >= 100)  buf[n++] = '0' + (f / 100) % 10;
	if (f >= 10)   buf[n++] = '0' + (f / 10) % 10;
	buf[n++] = '0' + f % 10;
	const char *as = " addr="; for (const char *p = as; *p; p++) buf[n++] = *p;
	sig_hex(buf, &n, si ? (unsigned long)si->si_addr : 0);
	const char *ps = " pc="; for (const char *p = ps; *p; p++) buf[n++] = *p;
	unsigned long pc = 0;
	if (ucv) pc = (unsigned long)((ucontext_t *)ucv)->uc_mcontext.pc;
	sig_hex(buf, &n, pc);
	buf[n++] = '\n';
	write(2, buf, n);
	signal(sig, SIG_DFL);
	raise(sig);
}

static uint32_t vsyncs;
static uint32_t renders;

/* Fast-forward speed level, cycled by SELECT+R1: 0=off, 1=2x, 2=3x, 3=uncapped.
 * 2x/3x: the frame limiter paces emulation at (level+1)*60fps and the
 * SF3000/R36SX present skips to keep display at 60fps. Uncapped: no pacing at
 * all (max the CPU can do), present every 2nd frame (frameskip). See
 * plat_sdl.c. Audio mutes while FF. */
int g_ff_level = 0;

static void toggle_fast_forward(int force_off)
{
	static int enable_audio_was = 1;

	if (force_off) {
		if (g_ff_level) { g_ff_level = 0; enable_audio = enable_audio_was; }
		return;
	}
	if (!ff_enabled) return;   /* per-core: fast-forward off */
	if (g_ff_level == 0) enable_audio_was = enable_audio;  /* snapshot on entry */
	g_ff_level = (g_ff_level + 1) % 4;               /* off → 2x → 3x → uncapped → off */
	enable_audio = g_ff_level ? 0 : enable_audio_was;      /* mute while FF */
}

// static int screenshot_file_name(char *name, size_t len) {
// 	char suffix[MAX_PATH];
//
// 	for (int i = last_screenshot; i < 10000; i++) {
// 		snprintf(suffix, MAX_PATH, "IMG_%04d.png", i);
// 		save_relative_path(name, len, suffix);
//
// 		if (access(name, F_OK) == -1) {
// 			last_screenshot = i;
// 			return 0;
// 		}
// 	}
// 	*name = '\0';
// 	return -1;
// }
//
// static int png_write_rgb565(const uint16_t *buf, png_structp png_ptr, int w, int h) {
// 	png_byte *row_pointer = calloc(w * 3, sizeof(png_byte));
// 	int ret = -1;
//
// 	if (!row_pointer)
// 		return ret;
//
// 	if (setjmp(png_jmpbuf(png_ptr)))
// 		goto finish;
//
// 	for (int i = 0; i < h; i++) {
// 		uint16_t *pbuf = &((uint16_t *)buf)[i * w];
// 		png_byte *prow = row_pointer;
//
// 		for (int j = 0; j < w; j++) {
// 			uint16_t px = *pbuf++;
// 			*prow++ = ((((px & 0xF800) >> 11) * 255 + 15) / 31);
// 			*prow++ = ((((px & 0x07E0) >> 5)  * 255 + 31) / 63);
// 			*prow++ = ((((px & 0x001F))       * 255 + 15) / 31);
// 		}
// 		png_write_row(png_ptr, row_pointer);
// 	}
// 	ret = 0;
//
// finish:
// 	if (row_pointer)
// 		free(row_pointer);
//
// 	return ret;
// }
//
// static int write_png(const uint16_t *buf, int w, int h, FILE *file) {
// 	png_structp png_ptr = NULL;
// 	png_infop info_ptr = NULL;
// 	int ret = -1;
//
// 	png_ptr = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
// 	if (!png_ptr)
// 		goto finish;
//
// 	info_ptr = png_create_info_struct(png_ptr);
// 	if (!info_ptr)
// 		goto finish;
//
// 	if (setjmp(png_jmpbuf(png_ptr)))
// 		goto finish;
//
// 	png_init_io(png_ptr, file);
//
// 	png_set_IHDR(png_ptr, info_ptr, w, h, 8,
// 	             PNG_COLOR_TYPE_RGB, PNG_INTERLACE_NONE,
// 	             PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
//
// 	png_write_info(png_ptr, info_ptr);
//
// 	if (png_write_rgb565(buf, png_ptr, w, h))
// 		goto finish;
//
// 	if (setjmp(png_jmpbuf(png_ptr)))
// 		goto finish;
//
// 	png_write_end(png_ptr, info_ptr);
// 	ret = 0;
//
// finish:
// 	png_destroy_write_struct(&png_ptr, &info_ptr);
// 	return ret;
// }

int screenshot(void) {
	return 0;
// 	FILE *fp;
// 	char filename[MAX_PATH];
// 	int w, h;
// 	void *buf = plat_prepare_screenshot(&w, &h, NULL);
// 	int ret = -1;
//
// 	if (screenshot_file_name(filename, MAX_PATH)) {
// 		PA_ERROR("No available filename for screenshot\n");
// 		return -1;
// 	}
//
// 	fp = fopen(filename, "wb");
// 	if (!fp)
// 		goto finish;
//
// 	if (write_png(buf, w, h, fp))
// 		goto finish;
//
// 	PA_INFO("Wrote screenshot to %s\n", filename);
// 	ret = 0;
//
// finish:
// 	if (fp)
// 		fclose(fp);
// 	return ret;
}

/* OSD overlay (battery, volume) is drawn by cubevol on /dev/fb1 (ARGB plane).
 * Hide: mmap fb1, memset zeros (cubevol has no signal handler so it won't
 *       redraw on its own — clear once is enough until next restart).
 * Show: restart cubevol via killall + spawn; the new instance draws battery
 *       and volume on init. cubevol shmem (/tmp/joy_key) is kernel-owned so
 *       readers (game cores) survive the restart. */
#include <sys/mman.h>
#include <linux/fb.h>
#include <stdlib.h>
int g_is_frogui = 0;
static void fb1_clear(void) {
	/* Persistent mmap (open once): the old per-call open+mmap+munmap+close ran
	 * during gameplay (every 30 frames) and churned syscalls + a full-plane
	 * mmap each time. Map once, then just memset. */
	static void *mem = NULL; static size_t len = 0; static int inited = 0;
	if (!inited) {
		inited = 1;
		int fd = open("/dev/fb1", O_RDWR);
		if (fd < 0) return;
		struct fb_fix_screeninfo finfo;
		if (ioctl(fd, FBIOGET_FSCREENINFO, &finfo) == 0 && finfo.smem_len > 0) {
			void *m = mmap(NULL, finfo.smem_len, PROT_READ|PROT_WRITE, MAP_SHARED, fd, 0);
			if (m != MAP_FAILED) { mem = m; len = finfo.smem_len; }
		}
		close(fd);   /* mmap survives close */
	}
	if (mem) memset(mem, 0, len);
}
static void fb1_set_visible(int visible) {
	int fd = open("/dev/fb1", O_RDWR);
	if (fd < 0) return;
	ioctl(fd, FBIOBLANK, visible ? FB_BLANK_UNBLANK : FB_BLANK_NORMAL);
	close(fd);
}
/* Custom mode clears cubevol's OSD. Stock mode blanks the plane during play
 * without destroying it, then reveals it in PicoArch and FrogUI menus. */
static void fb1_blank(int blank) {
	if (!blank) return;
	if (getenv("PICOARCH_AUTO_RESUME")) {
		/* Quick-resume boot: cubevol was just spawned (backgrounded, no
		 * sync) and may not have drawn its first OSD frame yet — a single
		 * clear here can land BEFORE that first draw and get overwritten.
		 * Retry across cubevol's typical startup window; it never redraws
		 * on its own, so once we win the race we stay hidden. */
		unsetenv("PICOARCH_AUTO_RESUME");
		for (int i = 0; i < 5; i++) {
			fb1_clear();
			if (i < 4) usleep(100000);
		}
		return;
	}
	fb1_clear();
}
/* Low-battery warning during play: fb1 is the primary buffer for it. fb1 is
 * the panel's native buffer (480x854 portrait on the SF3500, glyph stored
 * rotated), so fb1_glyph.h locates cubevol's real glyph rectangle, remembers
 * it, and draws the warning into exactly that spot with the matching rotation.
 * The pixels underneath are saved and put back when the warning goes away. */
#define FB1G_LOG(...) dbg_log("DBG " __VA_ARGS__)
#include "fb1_glyph.h"

/* Show at <= g_battery_warn% while discharging; hide again 3 points above that
 * (or on charge) so it doesn't flicker at the edge. Polled by the run loop
 * (~every 5s); the ADC read is cached and cheap. While shown it is redrawn on
 * every poll, which also repaints over any cubevol tick that lands on it. */
static void battery_warn_poll(void) {
	if (g_battery_warn <= 0) return;
	int charging = 0, pct = picoarch_battery_pct(&charging);
	if (pct < 0) return;
	int want = g_battery_warn_shown;
	if (charging || pct > g_battery_warn + 3) want = 0;
	else if (pct <= g_battery_warn) want = 1;
	if (want && !g_battery_warn_shown && fb1g_hdmi_connected()) {
		/* fb1 is a fixed portrait panel overlay: nothing sensible to draw on a TV (see fb1_glyph.h) */
		static int logged;
		if (!logged) { logged = 1; dbg_log("DBG battery_warn: HDMI connected, fb1 warning skipped\n"); }
		return;
	}
	if (want) {
		if (g_stock_battery && !g_battery_warn_shown) fb1_set_visible(1);  /* plane is blanked in stock mode */
		if (!fb1g_draw(pct) && !g_battery_warn_shown)
			dbg_log("DBG battery_warn: no glyph rectangle known, cannot draw warning\n");
	} else if (g_battery_warn_shown) {
		fb1g_undraw();
		if (g_stock_battery) fb1_set_visible(0);
	}
	if (want != g_battery_warn_shown)
		dbg_log("DBG battery_warn: pct=%d charging=%d threshold=%d -> %s\n", pct, charging, g_battery_warn, want ? "SHOW" : "hide");
	g_battery_warn_shown = want;
}
static void fb1_menu_enter(void) {
	if (g_is_frogui) return;
	if (g_stock_battery && g_battery_indicator) fb1_set_visible(1);
	/* Custom mode: the menu draws its own glyph, so take the warning glyph down
	 * for the duration (battery_warn_poll() redraws it on exit). */
	if (!g_stock_battery && g_battery_warn_shown) { fb1g_undraw(); g_battery_warn_shown = 0; }
	/* Filter is locked per-process (set from FrogUI settings at startup);
	 * no need to track or react to filter changes mid-game. */
}
static void fb1_menu_exit(void) {
	if (g_is_frogui) return;
	if (g_stock_battery) fb1_set_visible(g_battery_warn_shown);
	battery_warn_poll();
}

/* The built-in defaults of the generic (config file) keys.  Shared with the sparse "Save config"
 * writer, which needs them to know what a config file would inherit. */
static void set_generic_defaults(void)
{
	show_fps = 0;
	show_cpu = 0;
	limit_frames = 1;
	ff_enabled = 0;       /* off by default; enable per-core in the menu */
	rewind_enabled = 0;   /* off by default; reserves RAM + slows frames when on */
	audio_mono = 0;       /* keep core stereo channels separate by default */
	audio_buffer_size = 5;
	scale_size = SCALE_SIZE_ASPECT;  /* default: aspect — integer & full are slower on the HW scaler */
	aspect_ratio_mode = 1;           /* Native (merged Aspect-ratio control default) */
	scale_filter = SCALE_FILTER_NEAREST;
	optimize_text = 1;
}

void set_defaults(void)
{
	set_generic_defaults();
	show_hud = 1;
	enable_audio = 1;
	scale_effect = default_scale_effect;
	// max_upscale = 8;
	
	scale_update_scaler();

	if (current_audio_buffer_size < audio_buffer_size)
		current_audio_buffer_size = audio_buffer_size;

	for (size_t i = 0; i < core_options.len; i++) {
		const char *key = options_get_key(i);
		if (key)
			core_options.entries[i].value = core_options.entries[i].default_value;
	}

	options_update_changed();
}

#define TF_GLOBAL_CFG "/mnt/sdcard/frogui/global.cfg"
static char *read_cfg_file(const char *path);

/* What the generic keys would be if the file being saved did not exist: built-in defaults, then
 * global.cfg, and for a game file also the system file.  The live values are restored afterwards. */
static void config_baseline(int is_game, uint32_t *out)
{
	size_t n = config_generic_count();
	uint32_t *live = malloc(n * sizeof(*live));
	uint32_t sharpness_live = sf3000_sharpness;
	char sys_path[MAX_PATH];
	char *buf;

	if (!live) {
		config_generic_get(out);   /* no memory: baseline = live, i.e. only pre-existing keys get written */
		config_hotkey_baseline_clear();
		return;
	}
	config_generic_get(live);
	set_generic_defaults();
	sf3000_sharpness = 0;
	config_hotkey_baseline_clear();
	if (!g_is_frogui && (buf = read_cfg_file(TF_GLOBAL_CFG))) {
		config_read_generic(buf);
		config_hotkey_baseline_read(buf);
		free(buf);
	}
	if (is_game) {
		config_file_name(sys_path, MAX_PATH, 0);
		if ((buf = read_cfg_file(sys_path))) {
			config_read_generic(buf);
			config_hotkey_baseline_read(buf);
			free(buf);
		}
	}
	config_generic_get(out);
	config_generic_set(live);
	sf3000_sharpness = sharpness_live;
	free(live);
}

/* "Save config" / "Save global config" (the system file).  Sparse: the generic keys (aspect, FPS,
 * sharpness, ...) are written only when they differ from what the layers below would give, or
 * when the file already had them; core options and button binds are always written, since they
 * belong to the core.  So saving a palette no longer pins every inherited setting. */
int save_config(int is_game)
{
	char config_filename[MAX_PATH];
	FILE *config_file;
	char *existing;
	size_t n = config_generic_count();
	uint32_t *base = malloc(n * sizeof(*base));
	int filter_idx = config_generic_index("scale_filter");

	config_file_name(config_filename, MAX_PATH, is_game);
	DBG("DBG save_config(is_game=%d) → %s\n", is_game, config_filename);
	if (!base)
		return -1;
	existing = read_cfg_file(config_filename);     /* before the file is truncated */
	config_baseline(is_game, base);
	/* The filter is chosen by FrogUI and not editable here: never add it, only keep an existing line. */
	if (filter_idx >= 0)
		base[filter_idx] = (uint32_t)scale_filter;

	config_file = fopen(config_filename, "wb");
	if (!config_file) {
		fprintf(stderr, "Could not write config to %s (errno=%d)\n", config_filename, errno);
		free(existing);
		free(base);
		return -1;
	}

	config_write_sparse(config_file, base, existing);
	config_write_keys(config_file);

	fflush(config_file);
	fsync(fileno(config_file));
	fclose(config_file);
	DBG("DBG save_config: fclose done\n");

	if (is_game) {
		config_override = 1;
		config_game_filter = existing && config_has_key(existing, "scale_filter");
	}
	free(existing);
	free(base);

	return 0;
}

/* Read a whole file into a NUL-terminated heap buffer (config_find_value() runs strstr() on it;
 * the old buffer was exactly the file length with no terminator). NULL if missing/unreadable. */
static char *read_cfg_file(const char *path) {
	FILE *f = fopen(path, "rb");
	long length;
	char *buf;
	size_t got;

	if (!f)
		return NULL;
	if (fseek(f, 0, SEEK_END) != 0 || (length = ftell(f)) < 0 || fseek(f, 0, SEEK_SET) != 0) {
		fclose(f);
		return NULL;
	}
	buf = calloc(1, (size_t)length + 1);
	if (!buf) {
		fclose(f);
		return NULL;
	}
	got = fread(buf, 1, (size_t)length, f);
	buf[got] = '\0';
	fclose(f);
	return buf;
}

/* Settings are layered: global.cfg, then the system file, then the game file; a key that is
 * absent from a later file keeps the earlier value (config_read() skips absent keys).  Files
 * written by "Save config" hold every key, so for them this is the same as before: the game file
 * replaces the system file.  global.cfg does not exist unless someone creates it, and is not
 * applied to FrogUI itself. */
void load_config(void)
{
	char sys_path[MAX_PATH], game_path[MAX_PATH];
	char *buf;
	config_override = 0;
	config_game_filter = 0;
	hotkeys_clear();

	if (!g_is_frogui && (buf = read_cfg_file(TF_GLOBAL_CFG))) {
		DBG("DBG load_config: layer global %s\n", TF_GLOBAL_CFG);
		config_read(buf);
		free(buf);
	}

	config_file_name(sys_path, MAX_PATH, 0);
	if ((buf = read_cfg_file(sys_path))) {
		DBG("DBG load_config: layer system %s\n", sys_path);
		config_read(buf);
		free(buf);
	}

	config_file_name(game_path, MAX_PATH, 1);
	if (strcmp(game_path, sys_path) != 0) {
		if ((buf = read_cfg_file(game_path))) {
			DBG("DBG load_config: layer game %s\n", game_path);
			config_override = 1;
			config_game_filter = config_has_key(buf, "scale_filter");
			config_read(buf);
			free(buf);
		}
	} else if (access(sys_path, F_OK) == 0) {
		config_override = config_game_filter = 1;   /* no content: both names are the one file, as before */
	}

	hotkeys_resolve();
	plat_reinit();
}

void load_config_keys(void)
{
	char sys_path[MAX_PATH], game_path[MAX_PATH];
	char *sys_buf, *game_buf = NULL;
	int kcount = 0, applied = 0;
	const int *defbinds = NULL;

	/* Binds are layered like the settings: the system file first, then the game file.  A config
	 * with no "binddev = " section (a sparse override written by FrogUI) leaves the binds from the
	 * layer below untouched; "Save config" files carry the section, so they replace it as before. */
	config_file_name(sys_path, MAX_PATH, 0);
	config_file_name(game_path, MAX_PATH, 1);
	sys_buf = read_cfg_file(sys_path);
	if (strcmp(game_path, sys_path) != 0)
		game_buf = read_cfg_file(game_path);

	if (sys_buf && strstr(sys_buf, "binddev = ")) {
		config_read_keys(sys_buf);
		applied = 1;
	}
	if (game_buf && strstr(game_buf, "binddev = ")) {
		config_read_keys(game_buf);
		applied = 1;
	}
	free(sys_buf);
	free(game_buf);

	if (applied) {
		/* Force input device 0 menu to be bound to the default key */
		in_get_config(0, IN_CFG_BIND_COUNT, &kcount);
		defbinds = in_get_dev_def_binds(0);

		for(int i = 0; i < kcount; i++) {
			if (defbinds[IN_BIND_OFFS(i, IN_BINDTYPE_EMU)] == 1 << EACTION_MENU) {
				in_bind_key(0, i, 1 << EACTION_MENU, IN_BINDTYPE_EMU, 0);
			}
		}
	}
}

int remove_config(int is_game) {
	char config_filename[MAX_PATH];
	int ret;

	config_file_name(config_filename, MAX_PATH, is_game);
	ret = remove(config_filename);
	if (ret == 0)
		config_override = config_game_filter = 0;

	return ret;
}

static void rewind_apply(void);   /* defined below; applies rewind toggle live */

/* ---- Local play-time stats (no clock/RTC needed; monotonic elapsed). ----
 * Accumulate seconds per game into /mnt/sdcard/frogui/playtime.txt as
 * "<seconds>\t<content path>" lines; FrogUI reads it to show play time. */
#define PLAYTIME_FILE "/mnt/sdcard/frogui/playtime.txt"
#define PLAYSESSION_FILE "/mnt/sdcard/frogui/play_sessions.txt"
static long playtime_mono(void) {
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec;
}
static void playtime_add(const char *path, long add) {
	if (add <= 0 || !path || !*path) return;
	char (*paths)[MAX_PATH] = NULL; long *secs = NULL; int n = 0, cap = 0, found = 0;
	FILE *f = fopen(PLAYTIME_FILE, "r");
	if (f) {
		char line[MAX_PATH + 32];
		while (fgets(line, sizeof line, f)) {
			char *tab = strchr(line, '\t'); if (!tab) continue;
			*tab = 0; char *p = tab + 1;
			size_t pl = strcspn(p, "\r\n"); p[pl] = 0;
			if (n >= cap) { cap = cap ? cap*2 : 64;
				paths = realloc(paths, cap*sizeof(*paths)); secs = realloc(secs, cap*sizeof(*secs)); }
			snprintf(paths[n], MAX_PATH, "%s", p); secs[n] = atol(line); n++;
		}
		fclose(f);
	}
	for (int i = 0; i < n; i++) if (!strcmp(paths[i], path)) { secs[i] += add; found = 1; break; }
	f = fopen(PLAYTIME_FILE, "w");
	if (f) {
		for (int i = 0; i < n; i++) fprintf(f, "%ld\t%s\n", secs[i], paths[i]);
		if (!found) fprintf(f, "%ld\t%s\n", add, path);
		fflush(f); fsync(fileno(f)); fclose(f);
	}
	free(paths); free(secs);
}

/* Keep an append-only session ledger as well as the compact all-time totals.
 * Older cards only have playtime.txt; FrogUI falls back to that file. */
static void play_session_add(const char *path, long seconds) {
	if (!path || !*path || seconds <= 0) return;
	FILE *f = fopen(PLAYSESSION_FILE, "a");
	if (!f) return;
	time_t now = time(NULL);
	fprintf(f, "%ld\t%ld\t%s\n", (long)now, seconds, path);
	fflush(f); fsync(fileno(f)); fclose(f);
}

void handle_emu_action(emu_action action)
{
	static emu_action prev_action = EACTION_NONE;
	if (prev_action != EACTION_NONE && prev_action == action) return;

	switch (action)
	{
	case EACTION_NONE:
		break;
	case EACTION_MENU:
	{
		plat_sound_pause_for_menu();
#ifdef PLATFORM_SF3000
		extern int sf3000_use_hwdisp;
		DBG("DBG EACTION_MENU: use_hwdisp=%d filter=%d\n",
		        sf3000_use_hwdisp, scale_filter);
#endif
		toggle_fast_forward(1); /* Force FF off */
		sram_write();
		DBG("DBG EACTION_MENU: sram_write done\n");
#ifdef PLATFORM_SF3000
		/* Auto-save snapshot on menu open — only safe point to save
		 * mid-game (game is paused while menu is up). */
		if (g_autosave_autoload && !g_is_frogui) {
			int prev = state_slot;
			state_slot = 9;  /* reserved auto-save/auto-load slot (10th) */
			pa_state_write();
			state_slot = prev;
			sync();
			DBG("DBG autosave_autoload: state saved to slot 99 (menu open)\n");
		}
#endif
	}
#ifdef MMENU
		if (mmenu && content && content->path) {
			ShowMenu_t ShowMenu = (ShowMenu_t)dlsym(mmenu, "ShowMenu");
			MenuReturnStatus status = ShowMenu(content->path, state_allowed() ? save_template_path : NULL, plat_clean_screen());
			char disc_path[256];
			ChangeDisc_t ChangeDisc = (ChangeDisc_t)dlsym(mmenu, "ChangeDisc");

			if (status == kStatusExitGame) {
				should_quit = 1;
				plat_video_menu_leave();
			} else if (status == kStatusChangeDisc && ChangeDisc(disc_path)) {
				disc_replace_index(0, disc_path);
			} else if (status == kStatusOpenMenu) {
				plat_video_flip();
				fb1_menu_enter();
				menu_loop();
				fb1_menu_exit();
			} else if (status >= kStatusLoadSlot) {
				state_slot = status - kStatusLoadSlot;
				pa_state_read();
			} else if (status >= kStatusSaveSlot) {
				state_slot = status - kStatusSaveSlot;
				pa_state_write();
			}

			// release that menu key
			SDL_Event sdlevent;
			sdlevent.type = SDL_KEYUP;
			sdlevent.key.keysym.sym = SDLK_ESCAPE;
			SDL_PushEvent(&sdlevent);
		}
		else {
#endif
			fb1_menu_enter();
			DBG("DBG menu_loop: ENTER\n");
			menu_loop();
			DBG("DBG menu_loop: EXIT\n");
			/* FroggyKVM owns retro_run() for the lifetime of JavaTask. Ask it to
			 * unwind after Exit so this frontend can reach its shutdown loop. */
			if (should_quit && current_core.handle) {
				void (*request_exit)(void) = dlsym(current_core.handle, "froggykvm_request_exit");
				if (request_exit) request_exit();
			}
			fb1_menu_exit();
#ifdef MMENU
		}
#endif
		rewind_apply();   /* apply rewind on/off toggled in the menu, no restart */
		plat_sound_resume_from_menu();
		break;
	case EACTION_TOGGLE_HUD:
		show_hud = !show_hud;
		/* Force the hud to clear */
		plat_video_set_msg(NULL, 0, 0);
		break;
	case EACTION_SAVE_STATE:
		pa_state_write();
		break;
	case EACTION_LOAD_STATE:
		pa_state_read();
		break;
	case EACTION_TOGGLE_FF:
		toggle_fast_forward(0);
		break;
	case EACTION_SCREENSHOT:
		screenshot();
		break;
	case EACTION_QUIT:
		should_quit = 1;
		break;
	default:
		break;
	}

	prev_action = action;
}

static void show_startup_message(void) {
	const struct core_override *override = get_overrides();
	if (override && override->startup_msg) {
		plat_video_set_msg(override->startup_msg->msg, 2, override->startup_msg->msec);
	}
}

void pa_track_render(void) {
	renders++;
}

#define CPU_MSG_LEN 10
static void count_fps(void)
{
	char msg[HUD_LEN];
	static unsigned int nextsec = 0;
	static unsigned last_cpu_ticks = 0;
	unsigned int ticks = 0;

	if (show_hud && (show_fps || show_cpu)) {
		ticks = plat_get_ticks_ms();
		if (ticks > nextsec) {
			float last_time = (ticks - nextsec + 1000) / 1000.0f;

			if (last_time > 0) {
				char cpu_msg[CPU_MSG_LEN];
				char fps_msg[HUD_LEN - CPU_MSG_LEN];

				cpu_msg[0] = fps_msg[0] = '\0';
				nextsec = ticks + 1000;

				if (show_fps) {
					float vsyncsps = vsyncs / last_time;
					float rendersps = renders / last_time;
					vsyncs = 0;
					renders = 0;
					snprintf(fps_msg, sizeof(fps_msg), "FPS: %.1f (%.0f)", rendersps, vsyncsps);
				}

				if (show_cpu) {
					unsigned cpu_ticks = plat_cpu_ticks();
					if (cpu_ticks && last_cpu_ticks) {
						float cpu_percent = (cpu_ticks - last_cpu_ticks) / last_time;
						snprintf(cpu_msg, sizeof(cpu_msg), "%.1f%%", cpu_percent);
					}
					last_cpu_ticks = cpu_ticks;
				}

				snprintf(msg, HUD_LEN, "%-*s%*s",
				         (HUD_LEN - CPU_MSG_LEN - 1), fps_msg,
				         CPU_MSG_LEN - 1, cpu_msg);
				plat_video_set_msg(msg, 1, 1100);
			}
		}
		vsyncs++;

	}
}

static void adjust_audio(void) {
	static unsigned prev_audio_buffer_size = 0;

	if (!prev_audio_buffer_size)
		prev_audio_buffer_size = current_audio_buffer_size;

	current_audio_buffer_size = MAX(audio_buffer_size, audio_buffer_size_override);

	if (prev_audio_buffer_size != current_audio_buffer_size) {
		PA_INFO("Resizing audio buffer from %d to %d frames\n",
			prev_audio_buffer_size,
			current_audio_buffer_size);

		plat_sound_resize_buffer();
		prev_audio_buffer_size = current_audio_buffer_size;
	}

	if (current_core.retro_audio_buffer_status) {
		float occupancy = 1.0 - plat_sound_capacity();
		current_core.retro_audio_buffer_status(true, (int)(occupancy * 100), occupancy < 0.50);
	}
}

static void get_tag_name(const char* in_path, char* out_tag) {
	char tmp[MAX_PATH];
	char *slash, *paren;

	strncpy(tmp, in_path, MAX_PATH - 1);
	tmp[MAX_PATH - 1] = '\0';

	/* strip filename: remove everything after last '/' */
	slash = strrchr(tmp, '/');
	if (slash) *slash = '\0';

	/* parent dir name is the tag (e.g. "gb" from .../roms/gb/game.gbc) */
	slash = strrchr(tmp, '/');
	strncpy(out_tag, slash ? slash + 1 : tmp, MAX_PATH - 1);
	out_tag[MAX_PATH - 1] = '\0';

	/* extract pak name from parentheses if present: "PS1 (PCSX)" → "PCSX" */
	paren = strchr(out_tag, '(');
	if (paren) {
		char *close = strchr(paren + 1, ')');
		if (close) {
			*close = '\0';
			memmove(out_tag, paren + 1, strlen(paren + 1) + 1);
		}
	}
}

#ifdef PLATFORM_SF3000
/* ---- Rewind: per-frame serialized-state ring. Hold SELECT+B to rewind. ----
 * Each normal frame we serialize the core state into a ring. While rewinding we
 * drop the newest slot and unserialize the now-newest, then retro_run() renders
 * it (its +1 advance is discarded by the next step) → motion goes backward.
 * Capped by a RAM budget; disabled for cores whose state is too big. */
#define REWIND_BUDGET (16 * 1024 * 1024)
#define REWIND_BUDGET_R36SX (4 * 1024 * 1024)
#define REWIND_INTERVAL 6              /* capture every 6 frames (~10Hz) */
static unsigned char *g_rw_buf  = NULL;
static size_t         g_rw_ssize = 0;
static int            g_rw_cap = 0, g_rw_head = 0, g_rw_count = 0;

static void rewind_init(void) {
	if (g_is_frogui || !rewind_enabled || !current_core.retro_serialize_size) return;
	/* picodrive's retro_serialize writes more than retro_serialize_size() reports,
	 * overflowing the rewind ring → heap corruption (hang/black after a few
	 * frames). Disable rewind for it until that's addressed upstream. */
	if (core_name[0] && strstr(core_name, "picodrive")) {
		DBG("DBG rewind: disabled for picodrive (serialize size unreliable)\n");
		return;
	}
	extern int sf3000_is_r36sx(void);
	size_t budget = sf3000_is_r36sx() ? REWIND_BUDGET_R36SX : REWIND_BUDGET;
	size_t s = current_core.retro_serialize_size();
	if (s == 0 || s > budget) return;
	int cap = (int)(budget / s);
	if (cap < 2) return;
	if (cap > 1200) cap = 1200;          /* ~20s @60fps */
	g_rw_buf = malloc((size_t)cap * s);
	if (!g_rw_buf) return;
	g_rw_ssize = s; g_rw_cap = cap; g_rw_head = 0; g_rw_count = 0;
	DBG("DBG rewind: state=%zu cap=%d (%.1fs)\n", s, cap, cap / 60.0);
}

/* Apply the rewind toggle live (called when the menu closes) so enabling/disabling
 * it takes effect without restarting picoarch. */
static void rewind_apply(void) {
	if (rewind_enabled && !g_rw_buf) {
		rewind_init();
	} else if (!rewind_enabled && g_rw_buf) {
		free(g_rw_buf); g_rw_buf = NULL;
		g_rw_cap = g_rw_count = g_rw_head = 0; g_rw_ssize = 0;
	}
}
#else
static void rewind_apply(void) { }
#endif
#ifdef PLATFORM_SF3000
static void rewind_capture(void) {
	if (!g_rw_buf) return;
	if (current_core.retro_serialize(g_rw_buf + (size_t)g_rw_head * g_rw_ssize, g_rw_ssize)) {
		g_rw_head = (g_rw_head + 1) % g_rw_cap;
		if (g_rw_count < g_rw_cap) g_rw_count++;
	}
}

static int rewind_back(void) {
	if (!g_rw_buf || g_rw_count <= 1) return 0;
	g_rw_head = (g_rw_head - 1 + g_rw_cap) % g_rw_cap;   /* drop newest */
	g_rw_count--;
	int slot = (g_rw_head - 1 + g_rw_cap) % g_rw_cap;    /* now-newest */
	current_core.retro_unserialize(g_rw_buf + (size_t)slot * g_rw_ssize, g_rw_ssize);
	return 1;
}

#ifdef PLATFORM_SF3000
/* Steady-state frame statistics: one picoarch.log line per 300 frames with the time spent in
 * retro_run and in the video flip, how many frames took longer than 1/60 s, and how many audio
 * ring underruns/overruns happened in the window.  Cheap (two clock reads per frame). */
static unsigned long long st_now_us(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (unsigned long long)ts.tv_sec * 1000000ull + (unsigned long long)(ts.tv_nsec / 1000);
}
static void st_frame(unsigned long long run_us, unsigned long long flip_us) {
	static unsigned long long run_sum, run_max, flip_sum, flip_max;
	static unsigned n, late, u0, o0;
	extern void sf3000_audio_counters(unsigned *, unsigned *);
	run_sum += run_us;  if (run_us > run_max) run_max = run_us;
	flip_sum += flip_us; if (flip_us > flip_max) flip_max = flip_us;
	if (run_us + flip_us > 16700) late++;
	if (++n >= 300) {
		unsigned u, o;
		sf3000_audio_counters(&u, &o);
		DBG("DBG frame stats: core=%s run avg=%llu max=%llu us, flip avg=%llu max=%llu us, late=%u/300, audio underruns +%u overruns +%u\n",
		    core_name, run_sum / n, run_max, flip_sum / n, flip_max, late, u - u0, o - o0);
		run_sum = run_max = flip_sum = flip_max = 0;
		n = late = 0; u0 = u; o0 = o;
	}
}
#endif


static int rewind_held(void) {
	extern volatile uint32_t *sf3000_keys_ptr;
	extern volatile uint32_t sf3000_keys_filtered;
	if (!sf3000_keys_ptr) return 0;
	uint32_t r = sf3000_keys_filtered;  /* race-filtered */
	if (!hotkey_mask[HK_REWIND]) return 0;
	return (r & hotkey_mask[HK_REWIND]) == hotkey_mask[HK_REWIND];   /* default SELECT+B */
}
#endif

int main(int argc, char **argv) {
	setvbuf(stdout, NULL, _IONBF, 0);
	setvbuf(stderr, NULL, _IONBF, 0);
	/* The device launches us with a very low open-file limit (~16). Steady state
	 * is ~14 fds, so saving a state (state file + screenshot BMP) tips it over →
	 * "Too many open files" → freeze. Raise it. Try hard+soft to 8192 (works as
	 * root); fall back to raising soft up to the hard cap. */
	{
		struct rlimit rl;
		if (getrlimit(RLIMIT_NOFILE, &rl) == 0) {
			struct rlimit want = { 8192, 8192 };
			if (setrlimit(RLIMIT_NOFILE, &want) != 0) {
				rl.rlim_cur = rl.rlim_max;   /* soft up to hard */
				setrlimit(RLIMIT_NOFILE, &rl);
			}
		}
	}
	{
		struct sigaction sa;
		memset(&sa, 0, sizeof sa);
		sa.sa_sigaction = sigsegv_handler;
		sa.sa_flags = SA_SIGINFO;
		sigemptyset(&sa.sa_mask);
		sigaction(SIGSEGV, &sa, NULL);
		sigaction(SIGBUS,  &sa, NULL);
		sigaction(SIGABRT, &sa, NULL);
		sigaction(SIGILL,  &sa, NULL);
		sigaction(SIGFPE,  &sa, NULL);
	}
#ifdef PLATFORM_SF3000
	dbg_log("DBG picoarch start: text~%p (hi if 0x2x) argv1=%s next-bin=%s\n",
	        (void *)&picoarch_for_core, argc > 1 ? argv[1] : "?",
	        argc > 1 ? picoarch_for_core(argv[1]) : "?");
	fprintf(stderr, "TFDBG start pid=%d argv1=%s next-bin=%s\n", getpid(),
	        argc > 1 ? argv[1] : "?", argc > 1 ? picoarch_for_core(argv[1]) : "?");
	/* QUICK RESUME: if FrogUI launch and a last-game marker exists with
	 * quick-resume (settings key "auto_resume") on, redirect to that game.
	 * State restore itself only happens if autosave_autoload is also on
	 * (handled uniformly below for both this redirect and manual launches).
	 * Marker cleared on clean exit to FrogUI (Quit). */
	if (argc > 1 && strcmp(argv[1], FROGUI_CORE) == 0) {
		load_frogui_settings();
		if (g_quick_resume) {
			char lg_core[512], lg_rom[512];
			if (read_last_game(lg_core, sizeof(lg_core), lg_rom, sizeof(lg_rom))) {
				/* ANTI-SOFT-BRICK: a stale/invalid marker (missing rom) or a
				 * game that dies instantly would relaunch forever: black
				 * screen until the user pulls the card and edits
				 * last_game.txt on a PC. Validate the target and cap resume
				 * attempts per boot (/tmp resets on power cycle; the counter
				 * is cleared once content actually loads). */
				int tries = 0;
				FILE *tf = fopen("/tmp/resume_tries", "r");
				if (tf) { if (fscanf(tf, "%d", &tries) != 1) tries = 0; fclose(tf); }
				if (access(lg_rom, F_OK) != 0 || access(lg_core, F_OK) != 0) {
					DBG("DBG main: quick-resume target missing (%s) → clearing marker\n", lg_rom);
					clear_last_game();
				} else if (tries >= 2) {
					DBG("DBG main: quick-resume failed %d times this boot → clearing marker\n", tries);
					clear_last_game();
				} else {
					tf = fopen("/tmp/resume_tries", "w");
					if (tf) { fprintf(tf, "%d", tries + 1); fclose(tf); }
					DBG("DBG main: quick-resume redirect → %s + %s (try %d)\n",
					        lg_core, lg_rom, tries + 1);
					setenv("PICOARCH_AUTO_RESUME", "1", 1);
					execl(picoarch_for_core(lg_core), "picoarch", lg_core, lg_rom, NULL);
					/* fall through on execl failure */
				}
			}
		}
	}
#endif
	char content_path[MAX_PATH];
	char tag_name[MAX_PATH];

	if (argc > 1) {
		if (!strcmp(argv[1], "-h") || !strcmp(argv[1], "--help")) {
			printf("Usage: picoarch libretro_core content [NONE DMG LCD SCANLINE]\n");
			return 0;
		}
	}

	/* FrogUI is PicoArch's launcher core, not a game.  Establish this before
	 * plat_init(): the SF3000 audio driver powers the DAC independently of
	 * software volume, so starting it for the launcher leaves audible analogue
	 * noise even when FrogUI's volume setting is zero. */
	g_is_frogui = argc > 1 && argv[1] && strcmp(argv[1], FROGUI_CORE) == 0;
	const char *profile_env = getenv("PICOARCH_MEMORY_PROFILE");
	int j2me_profile = argc > 1 && argv[1] && strstr(argv[1], "j2me_libretro.so");
	memory_profile_enabled = j2me_profile || (profile_env && *profile_env);
	memory_profile_path = (profile_env && *profile_env) ? profile_env :
		"/mnt/sdcard/cubegm/logs/picoarch_j2me_memory.log";
	if (j2me_profile) {
		mkdir("/mnt/sdcard/cubegm/logs", 0777);
		unlink(memory_profile_path);
		#ifdef PLATFORM_SF3000
		j2me_process_snapshot();
		#endif
	}
	memory_profile("process_start");

	if (plat_init()) {
		quit(-1);
	}
	memory_profile("platform_ready");

	if (menu_init()) {
		quit(-1);
	}
	memory_profile("menu_ready");

	if (argc > 1 && argv[1]) {
		strncpy(core_path, argv[1], sizeof(core_path) - 1);
	} else {
		quit(-1);
	}

	if (argc > 2 && argv[2]) {
		strncpy(content_path, argv[2], sizeof(content_path) - 1);
	} else {
		quit(-1);
	}
	
	if (argc > 3 && argv[3]) {
		if (!strcmp(argv[3],"NONE")) default_scale_effect = SCALE_EFFECT_NONE;
		else if (!strcmp(argv[3],"DMG")) default_scale_effect = SCALE_EFFECT_DMG;
		else if (!strcmp(argv[3],"LCD")) default_scale_effect = SCALE_EFFECT_LCD;
		else default_scale_effect = SCALE_EFFECT_SCANLINE;
	}
	
	get_tag_name(content_path, tag_name);
	core_extract_name(core_path, core_name, sizeof(core_name));

	memory_profile("core_open_begin");
	if (core_open(core_path, tag_name)) {
		quit(-1);
	}
	memory_profile("core_open_done");

	content = content_init(content_path);
	if (!content) {
		PA_ERROR("Couldn't allocate memory for content path\n");
		quit(-1);
	}

	set_defaults();
	load_config();
	DBG("DBG main: post-load_config scale_filter=%d scale_size=%d override=%d\n",
	        scale_filter, scale_size, config_override);
#ifdef PLATFORM_SF3000
	/* Filter + quick-resume/autosave-autoload from FrogUI settings (games
	 * only; FrogUI stays SW). */
	if (strcmp(core_path, FROGUI_CORE) != 0) {
		load_frogui_settings();
		/* Re-apply brightness for games: plat_init's driver re-init reset the
		 * backlight to default, and only FrogUI restores its own. */
		if (g_brightness >= 0) apply_brightness(g_brightness);
		/* Record current game as "last game" so quick-resume can jump
		 * straight into it on next boot — independent of autosave/autoload. */
		if (g_quick_resume) {
			write_last_game(core_path, content_path);
		}
		/* Always try slot 99 auto state on ANY game launch (quick-resume
		 * boot redirect OR manual FrogUI pick) when autosave_autoload is on.
		 * state_resume silently falls through if slot 99 file doesn't exist. */
		if (g_autosave_autoload) {
			resume_slot = 9;  /* reserved auto-save/auto-load slot (10th) */
			DBG("DBG main: autosave_autoload → resume_slot=99\n");
		}
	}
	DBG("DBG main: post-FrogUI-override scale_filter=%d quick_resume=%d autosave_autoload=%d\n",
	        scale_filter, g_quick_resume, g_autosave_autoload);
#endif
	dbg_log("DBG M4: pre core_load\n");
	memory_profile("retro_init_begin");
	core_load();
	memory_profile("retro_init_done");
	dbg_log("DBG M5: core_load done\n");

	if (core_load_content(content)) {
		quit(-1);
	}
	memory_profile("content_loaded");
	dbg_log("DBG M6: content loaded, entering run loop\n");
	unlink("/tmp/resume_tries");   /* content runs: reset the quick-resume failure cap */

	/* Hide cubevol's battery/volume OSD (/dev/fb1) during gameplay. Skipped
	 * for FrogUI (the menu core) so the menu still shows battery. */
	fb1g_locate();   /* remember cubevol's glyph rectangle before anything clears it (logged, cached in /tmp) */
	if (!g_is_frogui) {
		if (g_stock_battery) fb1_set_visible(0);
		else fb1_blank(1);
		battery_warn_poll();
	}

	load_config_keys();

#ifdef MMENU

	mmenu = dlopen("libmmenu.so", RTLD_LAZY);
	if (mmenu) {
		ResumeSlot_t ResumeSlot = (ResumeSlot_t)dlsym(mmenu, "ResumeSlot");
		if (ResumeSlot) resume_slot = ResumeSlot();
	}
#endif
	show_startup_message();
	state_resume();
#ifdef PLATFORM_SF3000
	rewind_init();
#endif

	long play_start = playtime_mono();   /* for local play-time stats */

	do {
		count_fps();
		adjust_audio();
		core_frame_time_tick();
#ifdef PLATFORM_SF3000
		unsigned long long st_run0 = 0, st_run_us = 0;
		int st_have = 0;
		if (g_rw_buf && rewind_held() && rewind_back()) {
			current_core.retro_run();          /* render restored frame */
		} else {
			static int rw_fc = 0;
			#ifdef PLATFORM_SF3000
			static unsigned sf_run_n;
			if (sf_run_n < 24 || (sf_run_n && (sf_run_n % 600) == 0))
				DBG("DBG retro_run begin pid=%d n=%u core=%s quit=%d\n", getpid(), sf_run_n + 1, core_name, should_quit);
			++sf_run_n;
			#endif
			st_run0 = st_now_us();
			current_core.retro_run();
			st_run_us = st_now_us() - st_run0;
			st_have = 1;
			/* capture every REWIND_INTERVAL frames — per-frame serialize is too
			 * heavy (chops audio) and drains the ring too fast. */
			if (g_rw_buf && (++rw_fc % REWIND_INTERVAL) == 0)
				rewind_capture();
		}
#else
		current_core.retro_run();
#endif
#ifdef PLATFORM_SF3000
		unsigned long long st_flip0 = st_have ? st_now_us() : 0;
#endif
		if (!should_quit)
			plat_video_flip();
#ifdef PLATFORM_SF3000
		if (st_have && !g_is_frogui) st_frame(st_run_us, st_now_us() - st_flip0);
		/* Pace once per EMULATED frame (not per present) — frameskipping cores
		 * (mame2000) otherwise run their skipped frames unpaced -> too fast. */
		if (!g_is_frogui) {
			extern void sf3000_frame_limit(void);
			sf3000_frame_limit();
		}
#endif
		if (!g_is_frogui)
			sram_autosave();   /* flush in-game saves without waiting for a clean exit */
#ifdef PLATFORM_SF3000
		/* cubevol repaints its fb1 OSD only on a charge-% tick or volume press
		 * (rare), so re-clearing ~once a minute is plenty to keep it hidden with
		 * effectively zero in-game cost. */
		if (!g_is_frogui && !g_stock_battery) {
			static unsigned fb1_fc = 0;
			if ((++fb1_fc % 3600) == 0 && !g_battery_warn_shown) fb1_clear();
		}
		if (!g_is_frogui && g_battery_warn > 0) {
			static unsigned warn_fc = 0;
			if ((++warn_fc % 300) == 0) battery_warn_poll();
		}
#endif
	} while (!should_quit);

	if (!g_is_frogui) {  /* don't count time spent in the menu */
		long played = playtime_mono() - play_start;
		playtime_add(content_path, played);
		play_session_add(content_path, played);
	}
	/* Screenshot for recents/switcher art is updated on menu-enter (one route),
	 * not here: at exit the framebuffer is already torn down (black). */

	return quit(0);
}

/* moved to top of file */

int quit(int code) {
	menu_finish();
#ifdef PLATFORM_SF3000
	/* Final autosave before unloading core. */
	if (g_autosave_autoload && !g_is_frogui && current_core.retro_unload_game) {
		int prev = state_slot;
		state_slot = 9;  /* reserved auto-save/auto-load slot (10th) */
		pa_state_write();
		state_slot = prev;
		sync();
		DBG("DBG quit: autosave_autoload final save to slot 99\n");
	}
#endif
	core_unload();
	if (g_battery_warn_shown) { fb1g_undraw(); g_battery_warn_shown = 0; }
	/* Preserve and reveal cubevol's stock indicator across the exec back to FrogUI. */
	if (g_stock_battery) fb1_set_visible(1);   /* FrogUI hides the glyph itself when "Battery Indicator" is off */
	else fb1_clear();
	fb1_blank(0);   /* restore OSD overlay; next process re-blanks if needed */

#ifdef PLATFORM_SF3000
	/* exec() BEFORE plat_finish() — keeps fb0/dis fds open across exec.
	 * But first tear down HW display path: if hwdisp was active the
	 * display controller is pointed at driver.so's buffer, not fb0.
	 * video_driver_deinit restores fb0 so the next process can use it. */
	extern int sf3000_use_hwdisp;
	extern int  hwdisp_init(void);
	extern void hwdisp_deinit(void);

	/* Read launch.txt first to know the next process. */
	int next_is_standalone = 0;
	int next_is_video_player = 0;
	int next_is_image_viewer = 0;
	char core_path[512] = "", rom_path[512] = "", standalone_rom[512] = "";
	FILE *lf = fopen(LAUNCH_FILE, "r");
	if (lf) {
		if (fgets(core_path,      sizeof(core_path),      lf)) core_path[strcspn(core_path,           "\n")] = 0;
		if (fgets(rom_path,       sizeof(rom_path),       lf)) rom_path[strcspn(rom_path,             "\n")] = 0;
		if (fgets(standalone_rom, sizeof(standalone_rom), lf)) standalone_rom[strcspn(standalone_rom, "\n")] = 0;
		fclose(lf);
		unlink(LAUNCH_FILE);
		next_is_standalone = (strcmp(core_path, "standalone") == 0 && rom_path[0]);
		next_is_video_player = next_is_standalone &&
			strstr(rom_path, "/video_player") != NULL;
		next_is_image_viewer = next_is_standalone &&
			strstr(rom_path, "/image_viewer") != NULL;
	}
	if (!core_path[0] && !rom_path[0] && content_restart_requested) {
		snprintf(core_path, sizeof(core_path), "%s", restart_core_path);
		snprintf(rom_path, sizeof(rom_path), "%s", restart_content_path);
		content_restart_requested = 0;
		DBG("DBG restart: consuming one-shot relaunch for %s\n", rom_path);
	}

	DBG("DBG quit: use_hwdisp=%d next_standalone=%d core_path[0]=%d rom_path[0]=%d\n",
	        sf3000_use_hwdisp, next_is_standalone, !!core_path[0], !!rom_path[0]);
	/* Clean exit to FrogUI: clear last-game marker so next boot lands on
	 * FrogUI instead of auto-resuming.  Going to another game/standalone
	 * doesn't clear — that new launch will overwrite the marker. */
	if (!core_path[0] && !rom_path[0]) {
		clear_last_game();
		DBG("DBG quit: cleared last_game marker (going to FrogUI)\n");
	}
	/* WARM-BOOT marker: if we leave HCGE active, the next picoarch process
	 * (same PPID = same icube shell child) early-inits hwdisp in
	 * sf3000_fb_init so FrogUI doesn't try to SW-render onto a fb0 still
	 * routed through driver.so (would squish). */
	if (sf3000_use_hwdisp || next_is_standalone) {
		FILE *m = fopen("/tmp/picoarch_hcge_was_active", "w");
		if (m) { fprintf(m, "%d", (int)getppid()); fclose(m); }
	}
	/* Most legacy standalone apps expect the warm HCGE state. libffplayer is
	 * different: it owns the hardware media plane itself, and blocks forever
	 * if picoarch leaves driver.so/HCGE active across exec. Release HCGE for
	 * our native video and image viewers; preserve the PS1/DOS/Rockbox path. */
	if (!next_is_standalone || next_is_video_player || next_is_image_viewer) {
		hwdisp_deinit();
		DBG("DBG quit: hwdisp_deinit done\n");
	}
	/* libffplayer also owns AUDDEC/I2SO. Release only picoarch's proprietary
	 * audio engine so the firmware player can initialize its own path. */
	if (next_is_video_player || next_is_image_viewer) {
		extern void sf3000_sound_finish_for_exec(void);
		sf3000_sound_finish_for_exec();
		DBG("DBG quit: audio cleanup done for media app\n");
	}
	/* Let standalone apps initialize AUDDEC/I2SO after our audio thread has
	 * released it. */
	if (next_is_standalone && !next_is_video_player && !next_is_image_viewer) {
		extern void sf3000_sound_release_for_exec(void);
		sf3000_sound_release_for_exec();
		DBG("DBG quit: DAC released for standalone app\n");
	}
	/* Keep fb0/dis fds open across exec — closing them breaks the panel
	 * state recovery (was working in commit 6537239). */
	fflush(stderr);
	fsync(STDERR_FILENO);
	if (core_path[0] && rom_path[0]) {
		if (next_is_standalone) {
			chmod(rom_path, 0755);
			execl(rom_path, rom_path, standalone_rom[0] ? standalone_rom : NULL, NULL);
		} else {
			const char *next_bin = picoarch_for_core(core_path);
			DBG("DBG exec game: bin=%s core=%s rom=%s\n", next_bin, core_path, rom_path);
			execl(next_bin, "picoarch", core_path, rom_path, NULL);
			DBG("DBG exec game FAILED: errno=%d (%s)\n", errno, strerror(errno));
		}
	}
	/* A game hands off to FrogUI with exec(), so normal plat_finish() is not
	 * reached. Stop the game DAC before the launcher starts. */
	{
		extern void sf3000_sound_finish_for_exec(void);
		sf3000_sound_finish_for_exec();
	}
	DBG("DBG exec FrogUI fallback: bin=%s\n", PICOARCH_BIN);
	execl(PICOARCH_BIN, "picoarch", FROGUI_CORE, FROGUI_CORE, NULL);
	DBG("DBG exec FrogUI FAILED: errno=%d (%s)\n", errno, strerror(errno));
	/* execl failed — fall through to normal cleanup and exit */
#endif

	plat_finish();
	exit(code);
}
void request_content_restart(void)
{
#ifdef PLATFORM_SF3000
	if (!content || !content->path || !core_path[0])
		return;

	snprintf(restart_core_path, sizeof(restart_core_path), "%s", core_path);
	snprintf(restart_content_path, sizeof(restart_content_path), "%s", content->path);
	content_restart_requested = 1;
	DBG("DBG restart: armed one-shot relaunch for %s\n", content->path);
#endif
}
