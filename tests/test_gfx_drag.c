/* #3417: the queue can lag behind the X11 pointer. Exercise the actual
 * poller with both timings of a real release, without any scheduling races. */
#include "../src/ext_gfx.c"

static const SDL_Event input[] = {
    {.button = {.type = MY_SDL_MOUSEBUTTONDOWN, .button = 1, .x = 70}},
    {.window = {.type = MY_SDL_WINDOWEVENT, .event = MY_SDL_WINDOWEVENT_FOCUS_LOST}},
    {.window = {.type = MY_SDL_WINDOWEVENT, .event = MY_SDL_WINDOWEVENT_ENTER}},
    {.motion = {.type = MY_SDL_MOUSEMOTION, .state = 1, .x = 150}},
    {.button = {.type = MY_SDL_MOUSEBUTTONUP, .button = 1, .x = 150}},
};
static size_t cursor;
static Uint32 cached;
static int reenter;

static const char *driver(void) { return "x11"; }
static Uint32 global_buttons(int *x, int *y) { (void)x; (void)y; return 0; }
static Uint32 local_buttons(int *x, int *y) { (void)x; (void)y; return cached; }
static void pump(void) { cached = 0; }
static int next_event(SDL_Event *event) {
    if (!reenter && cursor == 2) cursor++;
    if (cursor == sizeof(input) / sizeof(*input)) return 0;
    *event = input[cursor++];
    if (event->type == MY_SDL_MOUSEBUTTONUP) cached = 0;
    return 1;
}

static int check_release(Uint32 state, int enter) {
    memset(&g_drag, 0, sizeof(g_drag));
    cursor = 0;
    cached = state;
    reenter = enter;
    SDL_Event ev;
    for (size_t i = 0; i < sizeof(input) / sizeof(*input); i++) {
        if (!enter && i == 2) continue;
        if (!poll_drag_event(&ev) || ev.type != input[i].type ||
            (ev.type == MY_SDL_WINDOWEVENT && ev.window.event != input[i].window.event) ||
            (ev.type == MY_SDL_MOUSEMOTION && ev.motion.x != 150) ||
            (ev.type == MY_SDL_MOUSEBUTTONUP && (ev.button.x != 150 || ev.button.button != 1))) {
            fprintf(stderr, "%s release (re-entry %d): event %zu out of order\n",
                    state ? "delayed" : "queued", enter, i);
            return 0;
        }
    }
    return !poll_drag_event(&ev) && !g_drag.down;
}

/* A missing native press is not a click where the drag finished. */
static int check_unknown_press(void) {
    memset(&g_drag, 0, sizeof(g_drag));
    g_drag.stale = 1;
    cursor = 3;
    SDL_Event ev;
    return poll_drag_event(&ev) && ev.type == MY_SDL_MOUSEMOTION &&
           !poll_drag_event(&ev) && !g_drag.stale && !g_drag.down && !g_drag.pending.type;
}

int main(void) {
    p_SDL_GetCurrentVideoDriver = driver;
    p_SDL_PollEvent = next_event;
    p_SDL_GetGlobalMouseState = global_buttons;
    p_SDL_GetMouseState = local_buttons;
    p_SDL_PumpEvents = pump;
    int ok = check_release(0, 0);
    ok &= check_release(1, 0);
    ok &= check_release(0, 1);
    ok &= check_release(1, 1);
    if (!check_unknown_press()) {
        fprintf(stderr, "release with no observed press produced a click\n");
        return 1;
    }
    if (!ok) return 1;
    puts("  PASS: held motion precedes a queued or delayed release, with no extra click");
    return 0;
}
