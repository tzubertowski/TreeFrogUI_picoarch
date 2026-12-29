/* Exercise the real SDL 1.2 event ring and PicoArch bindings without hardware. */
#include <assert.h>
#include <setjmp.h>
#include "../libpicofe/in_sdl.c"
#include "../plat_sf3000.c"

static struct in_sdl_state keyboard;
static int binds[SDLK_LAST * IN_BINDTYPE_COUNT];

static int poll_keys(void)
{
	int result[IN_BINDTYPE_COUNT] = {0};
	in_sdl_update(&keyboard, binds, result);
	return result[IN_BINDTYPE_PLAYER12];
}

static void key(int type, SDLKey k)
{
	SDL_Event ev = {0};
	ev.type = type;
	ev.key.keysym.sym = k;
	assert(SDL_PushEvent(&ev) == 0);
}

static void check_joysticks(void)
{
	struct in_sdl_state first = { .joy_id = 1 }, second = { .joy_id = 2 };
	/* Only the non-NULL marker and joy_id are used for synthetic events. */
	first.joy = second.joy = (SDL_Joystick *)&first;
	SDL_Event ev = {0};
	ev.type = SDL_JOYBUTTONDOWN;
	ev.jbutton.which = 2;
	ev.jbutton.state = SDL_PRESSED;
	assert(SDL_PushEvent(&ev) == 0);
	int down;
	assert(in_sdl_update_keycode(&first, &down) == -1);
	assert(in_sdl_update_keycode(&second, &down) == SDLK_WORLD_0 && down);
}

/* Step the real input producer without wall-clock sleeps. */
static jmp_buf done;
static uint32_t raw;
int __wrap_usleep(useconds_t us)
{
	static int step;
	assert(us == 8000);
	switch (++step) {
	case 1:
		raw = 1u << 13; /* Space, held for all three debounce samples */
		break;
	case 3:
	case 7: {
		SDL_Event filler = {0};
		filler.type = SDL_USEREVENT;
		while (SDL_PushEvent(&filler) == 0) {}
		break;
	}
	case 4:
		assert(poll_keys() == 0); /* press failed to enqueue */
		break;
	case 5:
		assert(poll_keys() == 8); /* retried */
		raw = 0;
		break;
	case 8:
		assert(poll_keys() == 8); /* release failed to enqueue */
		break;
	case 9:
		assert(poll_keys() == 0);
		longjmp(done, 1);
	}
	return 0;
}

int main(void)
{
	int down;
	assert(SDL_Init(SDL_INIT_VIDEO) == 0);
	binds[IN_BIND_OFFS(SDLK_SPACE, IN_BINDTYPE_PLAYER12)] = 8;
	binds[IN_BIND_OFFS(SDLK_LCTRL, IN_BINDTYPE_PLAYER12)] = 16;

	/* Chord and a short tap behind much more than one batch. */
	for (int i = 0; i < 110; i++)
		key(SDL_KEYUP, SDLK_LEFT);
	key(SDL_KEYDOWN, SDLK_SPACE);
	key(SDL_KEYDOWN, SDLK_LCTRL);
	key(SDL_KEYUP, SDLK_LCTRL);
	assert(poll_keys() == 24);
	assert(poll_keys() == 8);
	key(SDL_KEYUP, SDLK_SPACE);
	assert(poll_keys() == 0);

	/* The menu still consumes events individually and in order. */
	key(SDL_KEYDOWN, SDLK_SPACE);
	key(SDL_KEYUP, SDLK_SPACE);
	assert(in_sdl_update_keycode(&keyboard, &down) == SDLK_SPACE && down);
	assert(in_sdl_update_keycode(&keyboard, &down) == SDLK_SPACE && !down);
	assert(poll_keys() == 0);
	check_joysticks();

	/* 180 seconds at 60 polls/s, bursts exceeding one old batch per poll. */
	for (int i = 0; i < 180 * 60; i++) {
		for (int j = 0; j < 5; j++)
			key(SDL_KEYUP, SDLK_LEFT);
		key(i & 1 ? SDL_KEYUP : SDL_KEYDOWN, SDLK_SPACE);
		assert(poll_keys() == (i & 1 ? 0 : 8));
	}

	sf3000_keys_ptr = &raw;
	if (!setjmp(done))
		sf3000_input_thread_fn(NULL);
	SDL_Quit();
	puts("SDL input tests passed");
	return 0;
}
