#ifndef __MAIN_H__
#define __MAIN_H__

#include <stdbool.h>
#include "options.h"
#include "libretro.h"

#define MAX_PATH 512

typedef enum {
  EACTION_NONE = 0,
  EACTION_MENU,
  EACTION_TOGGLE_HUD,
  EACTION_TOGGLE_FF,
  EACTION_SAVE_STATE,
  EACTION_LOAD_STATE,
  EACTION_SCREENSHOT,
  EACTION_QUIT,
} emu_action;

extern bool should_quit;
extern unsigned current_audio_buffer_size;
extern char core_name[MAX_PATH];
extern int config_override;
extern int config_game_filter;   /* the game config itself sets scale_filter (FrogUI's filter must not override it) */

#ifdef MMENU
extern void* mmenu;
extern char save_template_path[MAX_PATH];
#endif

#ifdef DEBUG_LOGGING
#define PA_DEBUG(...) pa_log(RETRO_LOG_DEBUG, __VA_ARGS__)
#else
#define PA_DEBUG(...)
#endif

/* DBG(...) writes to stderr only when /mnt/sdcard/log.txt exists at startup.
 * Create the file to enable logging; delete to silence.  Decision cached on
 * first call. */
void dbg_log(const char *fmt, ...);
void memory_profile(const char *phase);
#define DBG(...) dbg_log(__VA_ARGS__)

#define PA_INFO(...) core_log_cb(RETRO_LOG_INFO, __VA_ARGS__)
#define PA_WARN(...) core_log_cb(RETRO_LOG_WARN, __VA_ARGS__)
#define PA_ERROR(...) core_log_cb(RETRO_LOG_ERROR, __VA_ARGS__)
#define PA_FATAL(...) do { core_log_cb(RETRO_LOG_ERROR, __VA_ARGS__); quit(-1); } while(0)

int screenshot(void);

void set_defaults(void);
int save_config(int is_game);
void load_config(void);
void load_config_keys(void);
int remove_config(int is_game);

void handle_emu_action(emu_action action);
void core_log_cb(enum retro_log_level level, const char *fmt, ...);
void pa_track_render(void);
int quit(int code);
void request_content_restart(void);

#endif /* __MAIN_H__ */
