/*
 * EigenScript Graphics Extension — SDL2 builtins.
 * Dynamically loads libSDL2 at runtime (no dev headers needed).
 *
 * Builtins: gfx_open, gfx_driver, gfx_close, gfx_clear, gfx_blend_mode, gfx_rect, gfx_line,
 *           gfx_point, gfx_circle, gfx_polygon, gfx_present, gfx_poll, gfx_ticks, gfx_delay,
 *           gfx_image_load, gfx_image_draw, gfx_image_capture, gfx_image_size, gfx_image_free,
 *           gfx_font_open, gfx_font_close,
 *           gfx_text, gfx_text_ink, gfx_text_width, gfx_text_height (proportional
 *           antialiased text via SDL2_ttf when available, #593)
 */

#include "eigenscript.h"
#include "ext_register.h"   /* register_gfx_builtins (#744) */
#include "ext_names.h"
#include "trace.h"   /* audio capture is a nondet input source (#579) */

#if EIGENSCRIPT_EXT_GFX

#include <dlfcn.h>
#include <locale.h>
#include <setjmp.h>

/* ---- SDL2 types (minimal, no headers needed) ---- */

typedef uint8_t  Uint8;
typedef uint32_t Uint32;
typedef int32_t  Sint32;

typedef struct { int x, y, w, h; } SDL_Rect;
typedef struct { Uint8 r, g, b, a; } SDL_Color;
typedef struct { float x, y; } SDL_FPoint;
typedef struct { SDL_FPoint position; SDL_Color color; SDL_FPoint tex_coord; } SDL_Vertex;
typedef struct { Sint32 scancode; Sint32 sym; uint16_t mod; Uint32 unused; } SDL_Keysym;
typedef struct { Uint32 type; Uint32 ts; Uint32 wid; Uint8 state; Uint8 rep; Uint8 p2; Uint8 p3; SDL_Keysym keysym; } SDL_KeyboardEvent;
typedef struct { Uint32 type; Uint32 ts; Uint32 wid; Uint32 which; Uint32 state; Sint32 x; Sint32 y; Sint32 xrel; Sint32 yrel; } SDL_MouseMotionEvent;  /* state (button mask) was missing: x/y decoded misaligned, breaking every real-mouse drag/hover (#599) */
typedef struct { Uint32 type; Uint32 ts; Uint32 wid; Uint32 which; Uint8 button; Uint8 state; Uint8 clicks; Uint8 p1; Sint32 x; Sint32 y; } SDL_MouseButtonEvent;
typedef struct { Uint32 type; Uint32 ts; Uint32 wid; Uint32 which; Sint32 x; Sint32 y; Uint32 direction; } SDL_MouseWheelEvent;
typedef struct { Uint32 type; Uint32 ts; Uint32 wid; Uint8 event; Uint8 p1; Uint8 p2; Uint8 p3; Sint32 data1; Sint32 data2; } SDL_WindowEvent;

typedef union {
    Uint32 type;
    SDL_KeyboardEvent key;
    SDL_MouseMotionEvent motion;
    SDL_MouseButtonEvent button;
    SDL_MouseWheelEvent wheel;
    SDL_WindowEvent window;
    struct { Uint32 type, ts; const void *msg; } syswm;
    Uint8 padding[64];
} SDL_Event;

typedef void SDL_Window;
typedef void SDL_Renderer;

#if defined(__linux__)
/* Minimal copies of the stable SDL/Xlib ABI used below.  The extension keeps
 * loading both libraries dynamically, so building EigenScript does not gain
 * an SDL or X11 development-header dependency. */
typedef struct { Uint8 major, minor, patch; } SDL_version;
typedef struct _XDisplay Display;
typedef unsigned long XID;
typedef XID Window;
typedef unsigned long Atom;
typedef struct {
    unsigned char *value;
    Atom encoding;
    int format;
    unsigned long nitems;
} XTextProperty;
typedef struct {
    SDL_version version;
    int subsystem;
    union {
        struct { Display *display; Window window; } x11;
        void *alignment_and_space[16];
    } info;
} SDL_SysWMinfo;
#define MY_SDL_SYSWM_X11 2
#define MY_SDL_SYSWMEVENT 0x201u
#define MY_X_BUTTON_PRESS 4
/* Prefix of SDL_SysWMmsg for X11, through XButtonEvent.button. */
typedef struct {
    SDL_version version;
    int subsystem;
    struct {
        int type;
        unsigned long serial;
        int send_event;
        Display *display;
        Window window, root, subwindow;
        unsigned long time;
        int x, y, x_root, y_root;
        unsigned int state, button;
    } xbutton;
} X11ButtonMessage;
#define MY_X_STD_ICC_TEXT_STYLE 3
#endif

typedef struct {
    int freq;
    uint16_t format;
    uint8_t channels;
    uint8_t silence;
    uint16_t samples;
    uint16_t padding;
    uint32_t size;
    void (*callback)(void*, uint8_t*, int);
    void *userdata;
} SDL_AudioSpec;

/* SDL2 constants */
#define MY_SDL_INIT_VIDEO       0x00000020u
#define MY_SDL_INIT_AUDIO       0x00000010u
#define MY_SDL_AUDIO_S16LSB     0x8010
#define MY_SDL_QUIT_EVENT       0x100u
#define MY_SDL_KEYDOWN          0x300u
#define MY_SDL_KEYUP            0x301u
#define MY_SDL_MOUSEMOTION      0x400u
#define MY_SDL_MOUSEBUTTONDOWN  0x401u
#define MY_SDL_MOUSEBUTTONUP    0x402u
#define MY_SDL_MOUSEWHEEL       0x403u
#define MY_SDL_WINDOWEVENT      0x200u
#define MY_SDL_WINDOWEVENT_ENTER 10
#define MY_SDL_WINDOWEVENT_FOCUS_LOST 13
#define MY_SDL_WINDOWPOS_CENTERED 0x2FFF0000
#define MY_SDL_WINDOW_RESIZABLE 0x00000020u
#define MY_SDL_RENDERER_ACCELERATED 0x02u
#define MY_SDL_RENDERER_PRESENTVSYNC 0x04u
#define MY_SDL_BLENDMODE_NONE   0x00
#define MY_SDL_BLENDMODE_BLEND  0x01
#define MY_SDL_BLENDMODE_ADD    0x02

/* ---- Function pointers ---- */

static void *g_sdl_lib = NULL;
#if defined(__linux__)
static int g_ctype_locale_warned = 0;
#endif
static SDL_Window *g_window = NULL;
static SDL_Renderer *g_renderer = NULL;
static struct {
    Uint32 down;     /* Presses already delivered to the caller. */
    Uint32 check;    /* Buttons held across a loss of focus. */
    Uint32 stale;    /* SDL still thinks a released button is down. */
    Uint32 missing;  /* Releases missed outside, detected on re-entry. */
#if defined(__linux__)
    Window window;
    int enabled_syswm;
#endif
    SDL_Event pending;
} g_drag;
static int (*p_SDL_GetRendererOutputSize)(SDL_Renderer*, int*, int*);

static int (*p_SDL_Init)(Uint32);
static void (*p_SDL_Quit)(void);
static const char* (*p_SDL_GetError)(void);
static const char* (*p_SDL_GetCurrentVideoDriver)(void);
static SDL_Window* (*p_SDL_CreateWindow)(const char*, int, int, int, int, Uint32);
static void (*p_SDL_DestroyWindow)(SDL_Window*);
static void (*p_SDL_SetWindowTitle)(SDL_Window*, const char*);
#if defined(__linux__)
static void (*p_SDL_GetVersion)(SDL_version*);
static int (*p_SDL_GetWindowWMInfo)(SDL_Window*, SDL_SysWMinfo*);
static Uint8 (*p_SDL_EventState)(Uint32, int);
#endif
static SDL_Renderer* (*p_SDL_CreateRenderer)(SDL_Window*, int, Uint32);
static void (*p_SDL_DestroyRenderer)(SDL_Renderer*);
static int (*p_SDL_SetRenderDrawColor)(SDL_Renderer*, Uint8, Uint8, Uint8, Uint8);
static int (*p_SDL_SetRenderDrawBlendMode)(SDL_Renderer*, int);
static int (*p_SDL_GetRenderDrawBlendMode)(SDL_Renderer*, int*);
static int (*p_SDL_RenderClear)(SDL_Renderer*);
static int (*p_SDL_RenderFillRect)(SDL_Renderer*, const SDL_Rect*);
static int (*p_SDL_RenderDrawLine)(SDL_Renderer*, int, int, int, int);
static int (*p_SDL_RenderDrawPoint)(SDL_Renderer*, int, int);
static void (*p_SDL_RenderPresent)(SDL_Renderer*);
static int (*p_SDL_PollEvent)(SDL_Event*);
static void (*p_SDL_PumpEvents)(void);
static int (*p_SDL_GetModState)(void);
static Uint32 (*p_SDL_GetMouseState)(int*, int*);
static Uint32 (*p_SDL_GetGlobalMouseState)(int*, int*);
static Uint32 (*p_SDL_GetTicks)(void);
static void (*p_SDL_Delay)(Uint32);
static int (*p_SDL_RenderSetClipRect)(SDL_Renderer*, const SDL_Rect*);
static int (*p_SDL_RenderReadPixels)(SDL_Renderer*, const SDL_Rect*, Uint32, void*, int);

/* Texture function pointers (for framebuffer blit) */
typedef void SDL_Texture;
static int (*p_SDL_RenderGeometry)(SDL_Renderer*, SDL_Texture*, const SDL_Vertex*, int,
                                   const int*, int);
#define MY_SDL_PIXELFORMAT_ARGB8888 0x16362004u
#define MY_SDL_TEXTUREACCESS_STREAMING 1
static SDL_Texture* (*p_SDL_CreateTexture)(SDL_Renderer*, Uint32, int, int, int);
static void (*p_SDL_DestroyTexture)(SDL_Texture*);
static int (*p_SDL_SetTextureBlendMode)(SDL_Texture*, int);
static int (*p_SDL_UpdateTexture)(SDL_Texture*, const SDL_Rect*, const void*, int);
static int (*p_SDL_RenderCopyEx)(SDL_Renderer*, SDL_Texture*, const SDL_Rect*, const SDL_Rect*, double, const void*, int);
static int (*p_SDL_SetTextureAlphaMod)(SDL_Texture*, Uint8);
static int (*p_SDL_RenderCopy)(SDL_Renderer*, SDL_Texture*, const SDL_Rect*, const SDL_Rect*);
static SDL_Texture* (*p_SDL_CreateTextureFromSurface)(SDL_Renderer*, void*);
static void (*p_SDL_FreeSurface)(void*);
static void *(*p_SDL_RWFromConstMem)(const void*, int);
static int (*p_SDL_QueryTexture)(SDL_Texture*, Uint32*, int*, int*, int*);

/* Framebuffer texture cache */
static SDL_Texture *g_fb_texture = NULL;
static int g_fb_w = 0, g_fb_h = 0;

/* Audio function pointers */
static int (*p_SDL_OpenAudioDevice)(const char*, int, const SDL_AudioSpec*, SDL_AudioSpec*, int);
static void (*p_SDL_CloseAudioDevice)(int);
static int (*p_SDL_QueueAudio)(int, const void*, Uint32);
static void (*p_SDL_LockAudioDevice)(int);
static void (*p_SDL_UnlockAudioDevice)(int);
static void (*p_SDL_PauseAudioDevice)(int, int);
static Uint32 (*p_SDL_GetQueuedAudioSize)(int);
static void (*p_SDL_ClearQueuedAudio)(int);
static Uint32 (*p_SDL_DequeueAudio)(int, void*, Uint32);

/* Audio state */
#define AUDIO_GENERATOR_MAX_SECONDS 30
/* Positive integer division rounds down, just like the former cast. */
#define AUDIO_MAX_DEVICE_RATE (INT_MAX / AUDIO_GENERATOR_MAX_SECONDS)
_Static_assert(AUDIO_MAX_DEVICE_RATE <= (double)INT_MAX / AUDIO_GENERATOR_MAX_SECONDS &&
               AUDIO_MAX_DEVICE_RATE + 1.0 > (double)INT_MAX / AUDIO_GENERATOR_MAX_SECONDS,
               "device rate must be the floor of the sample budget per second");
static int g_audio_device = 0;
static int g_audio_freq = 44100;
static int g_audio_channels = 1;
static int g_capture_device = 0;   /* #579: microphone/input device */
static int g_stream_device = 0;    /* live push/queue playback (musical typing, F-DS-17) */
static int g_stream_freq = 44100;
static int g_stream_channels = 1;

static int load_sdl2(void) {
    if (g_sdl_lib) return 1;

    g_sdl_lib = dlopen("libSDL2-2.0.so.0", RTLD_LAZY);
    if (!g_sdl_lib) g_sdl_lib = dlopen("libSDL2.so", RTLD_LAZY);
    if (!g_sdl_lib) return 0;

    int ok = 1;
    #define LOAD(name) do { \
        p_##name = dlsym(g_sdl_lib, #name); \
        if (!p_##name) { fprintf(stderr, "gfx: missing symbol %s\n", #name); ok = 0; } \
    } while(0)
    LOAD(SDL_Init); LOAD(SDL_Quit); LOAD(SDL_GetError);
    LOAD(SDL_CreateWindow); LOAD(SDL_DestroyWindow); LOAD(SDL_SetWindowTitle);
    LOAD(SDL_CreateRenderer); LOAD(SDL_DestroyRenderer);
    LOAD(SDL_SetRenderDrawColor); LOAD(SDL_SetRenderDrawBlendMode);
    LOAD(SDL_GetRenderDrawBlendMode); LOAD(SDL_SetTextureBlendMode);
    LOAD(SDL_RenderClear); LOAD(SDL_RenderFillRect);
    LOAD(SDL_RenderDrawLine); LOAD(SDL_RenderDrawPoint);
    LOAD(SDL_RenderPresent); LOAD(SDL_PollEvent); LOAD(SDL_PumpEvents);
    LOAD(SDL_GetTicks); LOAD(SDL_Delay);
    #undef LOAD
    /* Optional symbols — NULL is fine */
    p_SDL_GetCurrentVideoDriver = dlsym(g_sdl_lib, "SDL_GetCurrentVideoDriver");
    p_SDL_GetRendererOutputSize = dlsym(g_sdl_lib, "SDL_GetRendererOutputSize");
    p_SDL_GetModState = dlsym(g_sdl_lib, "SDL_GetModState");
    p_SDL_GetMouseState = dlsym(g_sdl_lib, "SDL_GetMouseState");
    p_SDL_GetGlobalMouseState = dlsym(g_sdl_lib, "SDL_GetGlobalMouseState");
    p_SDL_RenderSetClipRect = dlsym(g_sdl_lib, "SDL_RenderSetClipRect");
    p_SDL_RenderReadPixels = dlsym(g_sdl_lib, "SDL_RenderReadPixels");
    p_SDL_RenderGeometry = dlsym(g_sdl_lib, "SDL_RenderGeometry");
    p_SDL_RenderCopyEx = dlsym(g_sdl_lib, "SDL_RenderCopyEx");
    p_SDL_SetTextureAlphaMod = dlsym(g_sdl_lib, "SDL_SetTextureAlphaMod");
    p_SDL_CreateTexture = dlsym(g_sdl_lib, "SDL_CreateTexture");
    p_SDL_DestroyTexture = dlsym(g_sdl_lib, "SDL_DestroyTexture");
    p_SDL_UpdateTexture = dlsym(g_sdl_lib, "SDL_UpdateTexture");
    p_SDL_RenderCopy = dlsym(g_sdl_lib, "SDL_RenderCopy");
    p_SDL_CreateTextureFromSurface = dlsym(g_sdl_lib, "SDL_CreateTextureFromSurface");
    p_SDL_FreeSurface = dlsym(g_sdl_lib, "SDL_FreeSurface");
    p_SDL_RWFromConstMem = dlsym(g_sdl_lib, "SDL_RWFromConstMem");
    p_SDL_QueryTexture = dlsym(g_sdl_lib, "SDL_QueryTexture");
    p_SDL_OpenAudioDevice = dlsym(g_sdl_lib, "SDL_OpenAudioDevice");
    p_SDL_CloseAudioDevice = dlsym(g_sdl_lib, "SDL_CloseAudioDevice");
    p_SDL_QueueAudio = dlsym(g_sdl_lib, "SDL_QueueAudio");
    p_SDL_LockAudioDevice = dlsym(g_sdl_lib, "SDL_LockAudioDevice");
    p_SDL_UnlockAudioDevice = dlsym(g_sdl_lib, "SDL_UnlockAudioDevice");
    p_SDL_PauseAudioDevice = dlsym(g_sdl_lib, "SDL_PauseAudioDevice");
    p_SDL_GetQueuedAudioSize = dlsym(g_sdl_lib, "SDL_GetQueuedAudioSize");
    p_SDL_ClearQueuedAudio = dlsym(g_sdl_lib, "SDL_ClearQueuedAudio");
    p_SDL_DequeueAudio = dlsym(g_sdl_lib, "SDL_DequeueAudio");
#if defined(__linux__)
    p_SDL_GetVersion = dlsym(g_sdl_lib, "SDL_GetVersion");
    p_SDL_GetWindowWMInfo = dlsym(g_sdl_lib, "SDL_GetWindowWMInfo");
    p_SDL_EventState = dlsym(g_sdl_lib, "SDL_EventState");
#endif
    if (!ok) {
        dlclose(g_sdl_lib);
        g_sdl_lib = NULL;
        return 0;
    }
    return 1;
}

/* SDL selects its X11 text mode when video starts.  Always select UTF-8 so it
 * publishes a correct EWMH _NET_WM_NAME, regardless of later retitles. */
static void gfx_select_title_locale(void) {
#if defined(__linux__)
    if (!setlocale(LC_CTYPE, "C.UTF-8") && !g_ctype_locale_warned) {
        fprintf(stderr, "note: C.UTF-8 locale unavailable; non-ASCII window titles may be mis-encoded on this system\n");
        g_ctype_locale_warned = 1;
    }
#endif
}

#if defined(__linux__)
static int x11_window_info(SDL_SysWMinfo *info) {
    if (!p_SDL_GetVersion || !p_SDL_GetWindowWMInfo) return 0;
    memset(info, 0, sizeof(*info));
    p_SDL_GetVersion(&info->version);
    return p_SDL_GetWindowWMInfo(g_window, info) &&
           info->subsystem == MY_SDL_SYSWM_X11 && info->info.x11.display;
}
#endif

/* Set both title forms: SDL owns the UTF-8 EWMH property; Xlib converts the
 * legacy ICCCM property to STRING when possible and COMPOUND_TEXT otherwise.
 * On Wayland/non-X11, or if SDL/Xlib lacks any optional entry point, SDL's own
 * behavior is retained.  Title changes must never fail for this compatibility
 * enhancement. */
static void gfx_set_window_title(const char *title) {
    p_SDL_SetWindowTitle(g_window, title);
#if defined(__linux__)
    SDL_SysWMinfo info;
    if (!x11_window_info(&info)) return;

    void *x11 = dlopen("libX11.so.6", RTLD_NOW | RTLD_NOLOAD);
    if (!x11) return;
    int (*to_property)(Display *, char **, int, int, XTextProperty *) =
        dlsym(x11, "Xutf8TextListToTextProperty");
    void (*set_name)(Display *, Window, XTextProperty *) = dlsym(x11, "XSetWMName");
    int (*free_property)(void *) = dlsym(x11, "XFree");
    int (*flush)(Display *) = dlsym(x11, "XFlush");
    if (to_property && set_name && free_property && flush) {
        char *titles[1] = {(char *)title};
        XTextProperty property;
        memset(&property, 0, sizeof(property));
        if (to_property(info.info.x11.display, titles, 1,
                        MY_X_STD_ICC_TEXT_STYLE, &property) == 0) {
            set_name(info.info.x11.display, info.info.x11.window, &property);
            flush(info.info.x11.display);
            if (property.value) free_property(property.value);
        }
    }
    dlclose(x11);
#endif
}

/* ---- SDL_mixer (streaming background music) ----
 * Loaded separately and lazily (only when audio_music_* is first used) so the
 * core graphics binary keeps no hard dependency on libSDL2_mixer. Music plays
 * on the mixer's own audio device, alongside the existing SFX sample queue
 * (two SDL audio devices coexist; the OS mixes them). MP3 decode is provided
 * by SDL_mixer via libmpg123. */
#define MY_MIX_INIT_MP3    0x00000008
#define MY_AUDIO_S16SYS    0x8010
#define MY_MIX_MAX_VOLUME  128
static void *g_mixer_lib  = NULL;
static int   g_mixer_open = 0;
static void *g_music      = NULL;        /* current Mix_Music* */
static int   (*p_Mix_Init)(int);
static void  (*p_Mix_Quit)(void);
static int   (*p_Mix_OpenAudioDevice)(int, uint16_t, int, int, const char*, int);
static void  (*p_Mix_CloseAudio)(void);
static void *(*p_Mix_LoadMUS)(const char*);
static void  (*p_Mix_FreeMusic)(void*);
static int   (*p_Mix_PlayMusic)(void*, int);
static int   (*p_Mix_VolumeMusic)(int);
static int   (*p_Mix_HaltMusic)(void);

unsigned ext_gfx_live_handles(void) {
    unsigned live = 0;
    if (g_sdl_lib || g_window || g_renderer || g_fb_texture)
        live |= EIGS_LIVE_GFX;
    if (g_audio_device || g_capture_device || g_stream_device ||
        g_mixer_lib || g_mixer_open || g_music)
        live |= EIGS_LIVE_AUDIO;
    return live;
}

static int load_sdl_mixer(void) {
    if (g_mixer_lib) return 1;
    g_mixer_lib = dlopen("libSDL2_mixer-2.0.so.0", RTLD_LAZY);
    if (!g_mixer_lib) g_mixer_lib = dlopen("libSDL2_mixer.so", RTLD_LAZY);
    if (!g_mixer_lib) {
        fprintf(stderr, "audio_music: cannot load libSDL2_mixer "
                "(install libsdl2-mixer-2.0-0)\n");
        return 0;
    }
    int ok = 1;
    #define MLOAD(name) do { p_##name = dlsym(g_mixer_lib, #name); \
        if (!p_##name) { fprintf(stderr, "audio_music: missing %s\n", #name); ok = 0; } } while(0)
    MLOAD(Mix_Init); MLOAD(Mix_Quit);
    MLOAD(Mix_OpenAudioDevice); MLOAD(Mix_CloseAudio);
    MLOAD(Mix_LoadMUS); MLOAD(Mix_FreeMusic);
    MLOAD(Mix_PlayMusic); MLOAD(Mix_VolumeMusic); MLOAD(Mix_HaltMusic);
    #undef MLOAD
    if (!ok) { dlclose(g_mixer_lib); g_mixer_lib = NULL; return 0; }
    return 1;
}

/* ---- SDL2_ttf (proportional antialiased text, #593) ----
 * Loaded separately and lazily (first gfx_text / gfx_text_width /
 * gfx_text_height call) so the core graphics binary keeps no hard
 * dependency on libSDL2_ttf. THE FALLBACK IS LOAD-BEARING: when the lib
 * or a usable font file is missing (CI containers may have neither),
 * gfx_text renders through the 5x7 bitmap path exactly as before, and
 * the metrics builtins return the bitmap math (len*6*scale / 7*scale).
 *
 * Font discovery: EIGS_GFX_FONT (absolute path to a .ttf) wins; when it
 * is set but unreadable we warn once and stay on the bitmap font — a
 * nonexistent path is the deterministic off-switch the tests pin.
 * Otherwise a short list of common system fonts is probed. No
 * fontconfig dependency.
 *
 * Explicit fonts bypass discovery. Their bytes come from read_bytes_buf,
 * including on replay, and stay alive while SDL_ttf reads the stream. */

static void *g_ttf_lib = NULL;
static int g_ttf_state = 0;            /* 0 unprobed, 1 active, -1 unavailable */
static char g_ttf_font_path[512];

static int  (*p_TTF_Init)(void);
static void (*p_TTF_Quit)(void);
static void *(*p_TTF_OpenFont)(const char*, int);
static void *(*p_TTF_OpenFontRW)(void*, int, int);
static void (*p_TTF_CloseFont)(void*);
static int  (*p_TTF_SizeUTF8)(void*, const char*, int*, int*);
static int  (*p_TTF_FontHeight)(void*);
static void *(*p_TTF_RenderUTF8_Blended)(void*, const char*, SDL_Color);

/* TTF_Font* cache, one entry per pixel size actually used. */
#define TTF_FONT_CACHE_MAX 16
static struct { int px; void *font; } g_ttf_fonts[TTF_FONT_CACHE_MAX];
static int g_ttf_font_count = 0;

/* Map the gfx_text bitmap `scale` to a TTF pixel size. 6*scale + 2
 * keeps the rendered line height close to the bitmap cell (7*scale)
 * and the average advance narrower than the bitmap's 6*scale, so
 * existing fixed-width layouts don't overflow (scale 2 → 14 px). */
static int ttf_scale_to_px(int scale) {
    if (scale < 1) scale = 1;
    if (scale > (INT_MAX - 2) / 6) return 0;
    return 6 * scale + 2;
}

static int load_ttf(void);

static int ttf_available(void) {
    if (g_ttf_state) return g_ttf_state > 0;
    g_ttf_state = -1;

    const char *env = getenv("EIGS_GFX_FONT");
    if (env && *env) {
        if (access(env, R_OK) != 0) {
            fprintf(stderr, "gfx_text: EIGS_GFX_FONT '%s' is not readable; "
                    "using the bitmap font\n", env);
            return 0;
        }
        snprintf(g_ttf_font_path, sizeof g_ttf_font_path, "%s", env);
    } else {
        static const char *candidates[] = {
            "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
            "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
            "/usr/share/fonts/truetype/liberation2/LiberationSans-Regular.ttf",
            "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf",
            NULL
        };
        const char *found = NULL;
        for (int i = 0; candidates[i]; i++)
            if (access(candidates[i], R_OK) == 0) { found = candidates[i]; break; }
        if (!found) return 0;   /* silent: bitmap is the normal fallback */
        snprintf(g_ttf_font_path, sizeof g_ttf_font_path, "%s", found);
    }

    g_ttf_state = load_ttf() ? 1 : -1;
    return g_ttf_state > 0;
}

static int load_ttf(void) {
    if (g_ttf_lib) return 1;
    g_ttf_lib = dlopen("libSDL2_ttf-2.0.so.0", RTLD_LAZY);
    if (!g_ttf_lib) g_ttf_lib = dlopen("libSDL2_ttf.so", RTLD_LAZY);
    if (!g_ttf_lib) return 0;   /* silent: bitmap is the normal fallback */

    int ok = 1;
    #define TLOAD(name) do { p_##name = dlsym(g_ttf_lib, #name); \
        if (!p_##name) { fprintf(stderr, "gfx_text: missing %s\n", #name); ok = 0; } } while(0)
    TLOAD(TTF_Init); TLOAD(TTF_Quit);
    TLOAD(TTF_OpenFont); TLOAD(TTF_CloseFont);
    TLOAD(TTF_SizeUTF8); TLOAD(TTF_FontHeight);
    TLOAD(TTF_RenderUTF8_Blended);
    #undef TLOAD
    if (!ok || p_TTF_Init() != 0) {
        dlclose(g_ttf_lib);
        g_ttf_lib = NULL;
        return 0;
    }
    p_TTF_OpenFontRW = dlsym(g_ttf_lib, "TTF_OpenFontRW");
    return 1;
}

/* Cached TTF_Font* for a bitmap scale; NULL when the font can't open
 * (callers fall back to the bitmap path). */
static void* ttf_font_for_scale(int scale) {
    int px = ttf_scale_to_px(scale);
    if (!px) return NULL; /* Q7: use bitmap geometry when the font API cannot hold the size. */
    for (int i = 0; i < g_ttf_font_count; i++)
        if (g_ttf_fonts[i].px == px) return g_ttf_fonts[i].font;
    if (g_ttf_font_count >= TTF_FONT_CACHE_MAX)
        return g_ttf_fonts[0].font;   /* pathological size churn: reuse */
    void *font = p_TTF_OpenFont(g_ttf_font_path, px);
    g_ttf_fonts[g_ttf_font_count].px = px;
    g_ttf_fonts[g_ttf_font_count].font = font;   /* cache NULL too */
    g_ttf_font_count++;
    return font;
}

/* Draws borrow fonts and image textures through the last SDL call.
 * Keep lookup, use and close mutually exclusive, including gfx_close. */
static pthread_mutex_t gfx_mutex = PTHREAD_MUTEX_INITIALIZER;
static inline void gfx_unlock(pthread_mutex_t **lock) { pthread_mutex_unlock(*lock); }
#define GFX_LOCK() \
    pthread_mutex_t *gfx_lock __attribute__((cleanup(gfx_unlock))) = &gfx_mutex; \
    pthread_mutex_lock(gfx_lock)

#define FONT_NAME_SIZE 40
typedef struct GfxFont {
    struct GfxFont *next;
    void *font;
    unsigned char *bytes;
    char handle[FONT_NAME_SIZE];
} GfxFont;

#define FONT_PREFIX "@gfx-font:"
static GfxFont *open_fonts;
static int is_font_handle(const Value *v) {
    return v && v->type == VAL_STR &&
           strncmp(v->data.str, FONT_PREFIX, sizeof(FONT_PREFIX) - 1) == 0;
}

static GfxFont **font_link(const Value *handle) {
    GfxFont **link = &open_fonts;
    while (*link && strcmp((*link)->handle, handle->data.str) != 0)
        link = &(*link)->next;
    return link;
}

/* The host may start replay after earlier opens in this process. Preserve
 * the script-visible name even when the local counter has moved on. */
static Value *font_name(void) {
    TRACE_NONDET_TAKE("gfx_font_open");
    static uint64_t next_id;
    char name[FONT_NAME_SIZE];
    snprintf(name, sizeof name, FONT_PREFIX "%llu", (unsigned long long)++next_id);
    TRACE_NONDET_RECORD("gfx_font_open", make_str(name));
}

static void release_font(GfxFont **link) {
    GfxFont *entry = *link;
    *link = entry->next;
    p_TTF_CloseFont(entry->font);
    free(entry->bytes);
    free(entry);
}

static void ttf_teardown(void) {
    while (open_fonts) release_font(&open_fonts);
    if (!g_ttf_lib) { g_ttf_state = 0; g_ttf_font_count = 0; return; }
    for (int i = 0; i < g_ttf_font_count; i++)
        if (g_ttf_fonts[i].font) p_TTF_CloseFont(g_ttf_fonts[i].font);
    g_ttf_font_count = 0;
    p_TTF_Quit();
    dlclose(g_ttf_lib);
    g_ttf_lib = NULL;
    g_ttf_state = 0;
}

/* Scancode to key name — SDL2 scancodes */
static const char* scancode_name(int sc) {
    switch (sc) {
        case 4: return "a"; case 5: return "b"; case 6: return "c";
        case 7: return "d"; case 8: return "e"; case 9: return "f";
        case 10: return "g"; case 11: return "h"; case 12: return "i";
        case 13: return "j"; case 14: return "k"; case 15: return "l";
        case 16: return "m"; case 17: return "n"; case 18: return "o";
        case 19: return "p"; case 20: return "q"; case 21: return "r";
        case 22: return "s"; case 23: return "t"; case 24: return "u";
        case 25: return "v"; case 26: return "w"; case 27: return "x";
        case 28: return "y"; case 29: return "z";
        case 30: return "1"; case 31: return "2"; case 32: return "3";
        case 33: return "4"; case 34: return "5"; case 35: return "6";
        case 36: return "7"; case 37: return "8"; case 38: return "9";
        case 39: return "0";
        case 40: return "return"; case 41: return "escape";
        case 42: return "backspace"; case 43: return "tab";
        case 44: return "space";
        case 45: return "-"; case 46: return "=";
        case 47: return "["; case 48: return "]"; case 49: return "\\";
        case 51: return ";"; case 52: return "'";
        case 54: return ","; case 55: return "."; case 56: return "/";
        case 57: return "capslock";
        case 58: return "f1"; case 59: return "f2"; case 60: return "f3";
        case 61: return "f4"; case 62: return "f5"; case 63: return "f6";
        case 64: return "f7"; case 65: return "f8"; case 66: return "f9";
        case 67: return "f10"; case 68: return "f11"; case 69: return "f12";
        case 73: return "insert"; case 74: return "home";
        case 75: return "pageup"; case 76: return "delete";
        case 77: return "end"; case 78: return "pagedown";
        case 79: return "right"; case 80: return "left";
        case 81: return "down"; case 82: return "up";
        default: return "";
    }
}

/* ---- Builtins ---- */

/* #1007: the drawing surface reads RUNS of list elements as `eigs_float_arg(&(), __func__)`
 * with no type check. `Value`'s union overlaps `double num` with
 * `char *str`, so an unchecked read reinterprets a pointer as a double
 * and then `(int)`-casts it — the read itself is the defect, which is why
 * every guard built on these helpers sits BEFORE it: ARG_GUARD raises
 * type_mismatch in every EIGS_STRICT state (#2502) and returns without
 * performing the pun.
 *
 * `to` is clamped to the list count so an OPTIONAL trailing argument
 * (gfx_rect's alpha, gfx_text's scale) can be named unconditionally.
 * Caller must have established that `arg` is a VAL_LIST. */
static int gfx_nums(Value *arg, int from, int to) {
    int cnt = arg->data.list.count;
    if (to > cnt) to = cnt;
    for (int i = from; i < to; i++) {
        if ((list_elem_type(arg, i) != VAL_FLOAT && list_elem_type(arg, i) != VAL_INT)) return 0;
    }
    return 1;
}

/* Every element of a sample list is a number. Used by the audio helpers
 * whose per-element read COERCES a non-number to 0.0 (audio_mix,
 * audio_gain, audio_envelope): there is no single stand-in to name, so
 * those sites use STRICT_REQUIRE and this predicate, checked BEFORE the
 * output list is built so a strict raise leaks nothing. */
static int gfx_list_all_num(Value *l) {
    if (!l || l->type != VAL_LIST) return 0;
    for (int i = 0; i < l->data.list.count; i++) {
        if ((list_elem_type(l, i) != VAL_FLOAT && list_elem_type(l, i) != VAL_INT)) return 0;
    }
    return 1;
}

/* #1007 round 3: the CONTAINER half of the sample-list check. Round 1 made a
 * wrong-typed sample ELEMENT loud (inside audio_convert_samples), and left the
 * container itself silent one line above it: `samples->type != VAL_LIST` just
 * `return NULL`, and every caller reads that NULL as the documented "nothing
 * to play" and answers 0. So `audio_play of ["a"]` raised while
 * `audio_play of 42` did not, which is the same asymmetry the three audio
 * *_open builtins had between their element and arity halves.
 *
 * `null` stays quiet: audio_convert_samples answers NULL for a NULL argument
 * too, and "play nothing" is a legitimate call. So only a PRESENT, non-null
 * argument that is neither a list nor a buffer is a caller mistake. */
static int gfx_bad_samples(Value *v) {
    return v && v->type != VAL_NULL
             && v->type != VAL_LIST && v->type != VAL_BUFFER;
}

static int ttf_render_supported(void) {
    return load_sdl2() && p_SDL_CreateTextureFromSurface && p_SDL_FreeSurface &&
           p_SDL_QueryTexture && p_SDL_DestroyTexture && p_SDL_RenderCopy;
}

extern Value *builtin_read_bytes_buf(Value *arg);

/* Both native decoders borrow packed bytes from a traced file read. */
static Uint8 *gfx_file_bytes(Value *path, int *size, const char *who) {
    Value *buffer = builtin_read_bytes_buf(path);
    if (!buffer || buffer->type != VAL_BUFFER) {
        if (buffer) val_decref(buffer);
        if (!g_has_error) rt_error(EK_IO, 0, "%s: cannot read file bytes", who);
        return NULL;
    }
    int count = buffer->data.buffer.count;
    *size = count;
    Uint8 *bytes = xmalloc(count ? EIGS_NARROW(size_t, count) : 1);
    for (int i = 0; i < count; ++i) {
        if (!buffer_byte_at(buffer, i, &bytes[i], who)) {
            free(bytes);
            val_decref(buffer);
            return NULL;
        }
    }
    val_decref(buffer);
    return bytes;
}

/* gfx_font_open of [path, pixels] — open a TrueType font from traced bytes. */
Value* builtin_gfx_font_open(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "gfx_font_open");
    if (reject_nul_args(arg, 0, 8, "gfx_font_open")) return make_null();
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count != 2 ||
              list_elem_type(arg, 0) != VAL_STR || !gfx_nums(arg, 1, 2),
              "gfx_font_open", "[string path, number pixels]", make_null());
    int64_t px;
    /* FreeType stores pixels per em in an unsigned short. */
    if (!eigs_list_int_range(arg, 1, 1, 65535, &px, "gfx_font_open"))
        return make_null();

    int count;
    Uint8 *bytes = gfx_file_bytes(list_get_ref(arg, 0), &count, "gfx_font_open");
    if (!bytes) return make_null();
    GFX_LOCK();
    if (!ttf_render_supported() || !p_SDL_RWFromConstMem || !load_ttf() || !p_TTF_OpenFontRW) {
        free(bytes);
        rt_error(EK_IO, 0, "gfx_font_open: SDL2_ttf with memory font support is unavailable");
        return make_null();
    }

    /* freesrc=1 transfers the stream to SDL_ttf even on failure. The
     * underlying memory is ours until TTF_CloseFont closes that stream. */
    void *stream = p_SDL_RWFromConstMem(bytes, count);
    void *font = stream ? p_TTF_OpenFontRW(stream, 1, EIGS_NARROW(int, px)) : NULL;
    if (!font) {
        free(bytes);
        rt_error(EK_VALUE, 0, "gfx_font_open: cannot open font: %s", p_SDL_GetError());
        return make_null();
    }
    Value *name = font_name();
    if (!is_font_handle(name) || strlen(name->data.str) >= FONT_NAME_SIZE
        || *font_link(name)) {
        p_TTF_CloseFont(font);
        free(bytes);
        val_decref(name);
        if (!g_has_error) rt_error(EK_IO, 0, "gfx_font_open: invalid replay handle");
        return make_null();
    }
    GfxFont *entry = xmalloc(sizeof *entry);
    entry->font = font;
    entry->bytes = bytes;
    memcpy(entry->handle, name->data.str, strlen(name->data.str) + 1);
    entry->next = open_fonts;
    open_fonts = entry;
    return name;
}

/* gfx_font_close of font — release the font and its backing bytes. */
Value* builtin_gfx_font_close(Value *arg) {
    if (reject_nul_args(arg, 0, 1, "gfx_font_close")) return make_null();
    ARG_GUARD(!is_font_handle(arg), "gfx_font_close", "a font handle", make_null());
    GFX_LOCK();
    GfxFont **link = font_link(arg);
    if (*link) release_font(link);
    else rt_error(EK_VALUE, 0, "gfx_font_close: closed or unknown font handle");
    return make_null(); /* font close releases the resource. */
}

static struct GfxImage *images;

/* After an outside release SDL considers the next press a duplicate.
 * Request native events only while waiting for that press. */
static void watch_drag_press(int watch) {
#if defined(__linux__)
    if (!watch) {
        if (g_drag.enabled_syswm) p_SDL_EventState(MY_SDL_SYSWMEVENT, 0);
        g_drag.enabled_syswm = 0;
        g_drag.window = 0;
    } else if (!g_drag.window && p_SDL_EventState) {
        SDL_SysWMinfo info;
        if (x11_window_info(&info)) {
            g_drag.window = info.info.x11.window;
            g_drag.enabled_syswm = !p_SDL_EventState(MY_SDL_SYSWMEVENT, 1);
        }
    }
#else
    (void)watch;
#endif
}

/* gfx_open of [width, height, title] */
Value* builtin_gfx_open(Value *arg) {
    STRICT_LIST_MAX(arg, 3, "gfx_open");
    if (reject_nul_args(arg, 0, 8, "gfx_open")) return make_null();
    /* #1007: the arg-list SHAPE, converted out of its #971 deferral marker. A wrong
     * arity used to answer the same 0 the missing-libSDL2 path answers,
     * so "you called it wrong" and "this machine has no SDL" were the
     * same value. */
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count < 3,
              "gfx_open", "[number width, number height, title]", make_bool(0));
    /* #1007: width and height were read as `eigs_float_arg(&(), __func__)` with no type check
     * while the title on the very next line WAS checked. Value's union
     * overlaps `double num` with `char *str`, so gfx_open of ["800","600",t]
     * reinterpreted a pointer as a double and int-cast it — in practice a
     * tiny denormal, so the window opened 0x0 and gfx_open answered 1. */
    ARG_GUARD((list_elem_type(arg, 0) != VAL_FLOAT && list_elem_type(arg, 0) != VAL_INT) ||
              (list_elem_type(arg, 1) != VAL_FLOAT && list_elem_type(arg, 1) != VAL_INT),
              "gfx_open", "[number width, number height, title]", make_bool(0));
    int64_t width, height;
    if (!eigs_list_magnitude(arg, 0, INT_MIN, INT_MAX, &width, "gfx_open") ||
        !eigs_list_magnitude(arg, 1, INT_MIN, INT_MAX, &height, "gfx_open"))
        return make_null();
    int w = EIGS_NARROW(int, width), h = EIGS_NARROW(int, height);
    ARG_GUARD(list_elem_type(arg, 2) != VAL_STR, "gfx_open", "a string title", make_bool(0));
    const char *title = list_get_ref(arg, 2)->data.str;

    GFX_LOCK();
    if (images) {
        rt_error(EK_VALUE, 0, "gfx_open: close the current window before replacing its images");
        return make_bool(0);
    }
    gfx_select_title_locale();
    if (!load_sdl2()) {
        fprintf(stderr, "gfx_open: cannot load libSDL2\n");
        return make_bool(0);  /* Missing SDL is an environmental open failure. */
    }
    if (p_SDL_Init(MY_SDL_INIT_VIDEO) < 0) {
        fprintf(stderr, "gfx_open: SDL_Init failed: %s\n", p_SDL_GetError());
        return make_bool(0);  /* SDL_Init failed -- detail printed on stderr above */
    }
    watch_drag_press(0);
    g_window = p_SDL_CreateWindow(title, MY_SDL_WINDOWPOS_CENTERED, MY_SDL_WINDOWPOS_CENTERED, w, h, MY_SDL_WINDOW_RESIZABLE);
    if (!g_window) {
        fprintf(stderr, "gfx_open: SDL_CreateWindow failed: %s\n", p_SDL_GetError());
        return make_bool(0);
    }
    g_renderer = p_SDL_CreateRenderer(g_window, -1, MY_SDL_RENDERER_ACCELERATED | MY_SDL_RENDERER_PRESENTVSYNC);
    if (!g_renderer) {
        g_renderer = p_SDL_CreateRenderer(g_window, -1, 0);
    }
    if (!g_renderer) {
        fprintf(stderr, "gfx_open: SDL_CreateRenderer failed\n");
        p_SDL_DestroyWindow(g_window);
        g_window = NULL;
        return make_bool(0);  /* SDL_CreateRenderer failed on both attempts -- 0 open result; the window is destroyed and g_window NULLed first */
    }
    if (p_SDL_SetRenderDrawBlendMode(g_renderer, MY_SDL_BLENDMODE_BLEND) < 0) {
        fprintf(stderr, "gfx_open: cannot enable alpha blending: %s\n", p_SDL_GetError());
        p_SDL_DestroyRenderer(g_renderer);
        g_renderer = NULL;
        p_SDL_DestroyWindow(g_window);
        g_window = NULL;
        return make_bool(0); /* renderer setup failed. */
    }
    memset(&g_drag, 0, sizeof(g_drag));
    gfx_set_window_title(title);
    return make_bool(1);
}

/* gfx_driver of null — SDL can be loaded for audio alone. */
Value* builtin_gfx_driver(Value *arg) {
    REQUIRE_NO_ARG(arg, "gfx_driver");
    TRACE_NONDET_TAKE("gfx_driver");
    GFX_LOCK();
    const char *driver = g_window && p_SDL_GetCurrentVideoDriver
                         ? p_SDL_GetCurrentVideoDriver() : NULL;
    TRACE_NONDET_RECORD("gfx_driver", driver ? make_str(driver) : make_null());
}

/* Q7 helpers shared by the geometry builtins below. Output dimensions are
 * renderer pixels (not window coordinates, which can differ on HiDPI). */
static EigsRect gfx_drawable(void) {
    EigsRect area = {0, 0, 0, 0};
    if (g_renderer && p_SDL_GetRendererOutputSize &&
        p_SDL_GetRendererOutputSize(g_renderer, &area.w, &area.h) != 0)
        area.w = area.h = 0;
    return area;
}

static int gfx_colour(const Value *arg, int first, int alpha, int colour[4],
                      const char *who) {
    colour[3] = 255;
    for (int i = 0; i < 3; ++i)
        if (!eigs_list_bounded(arg, first+i, 0, 255, &colour[i], who)) return 0;
    return !alpha || arg->data.list.count <= first+3 ||
           eigs_list_bounded(arg, first+3, 0, 255, &colour[3], who);
}

/* gfx_colour bounds every component to [0, 255], so each narrows to Uint8. */
static void gfx_draw_colour(const int colour[4], int alpha) {
    p_SDL_SetRenderDrawColor(g_renderer, EIGS_NARROW(Uint8, colour[0]),
                             EIGS_NARROW(Uint8, colour[1]),
                             EIGS_NARROW(Uint8, colour[2]),
                             EIGS_NARROW(Uint8, alpha));
}

/* Rect geometry narrows the origin and length independently before adding
 * them in eigs_geom_shape. Preserve that order in positioned ink metrics. */
typedef struct { double start, length; } GfxSpan;

static GfxSpan gfx_span(long double first, long double last) {
    return (GfxSpan){(double)first, (double)(last - first)};
}

/* Derived edges may overflow outward when long double is binary64.
 * Intersect edges separately, before subtracting to form a width: a huge
 * circle can have left=-inf/right=+inf without ever forming -inf+inf.
 * The stack list borrows only immediate float slots, and never escapes. */
static int gfx_edges_ld(long double x, long double y, long double right, long double bottom,
                        const EigsRect *area, EigsShape *shape, const char *who) {
    memset(shape, 0, sizeof *shape);
    shape->empty = 1;
    if (area->w <= 0 || area->h <= 0) return 1;
    right = fminl((long double)area->x + area->w, right);
    bottom = fminl((long double)area->y + area->h, bottom);
    x = fmaxl(area->x, x); y = fmaxl(area->y, y);
    if (x >= right || y >= bottom) return 1;
    GfxSpan h = gfx_span(x, right), v = gfx_span(y, bottom);
    EigsSlot slots[4] = { slot_from_f64(h.start), slot_from_f64(v.start),
                         slot_from_f64(h.length), slot_from_f64(v.length) };
    Value args = { .type = VAL_LIST, .data.list = { .items = slots, .count = 4, .capacity = 4 } };
    return eigs_geom_shape(&args, 0, EIGS_RECT, area, shape, who);
}

/* Callers have finite offsets or offsets that overflow toward +inf, and
 * positive extents. In particular, framebuffer w*scale may be +inf while
 * its finite origin still clips safely through the complete rectangle. */
static int gfx_rect_ld(long double x, long double y, long double w, long double h,
                       const EigsRect *area, EigsShape *shape, const char *who) {
    if (w <= 0 || h <= 0) {
        memset(shape, 0, sizeof *shape); shape->empty = 1; return 1;
    }
    return gfx_edges_ld(x, y, x+w, y+h, area, shape, who);
}

static void gfx_fill_shape(const EigsShape *shape) {
    if (shape->empty) return;
    SDL_Rect rect = {shape->x, shape->y, shape->w, shape->h};
    p_SDL_RenderFillRect(g_renderer, &rect);
}

/* gfx_clear of [r, g, b] */
Value* builtin_gfx_clear(Value *arg) {
    STRICT_LIST_MAX(arg, 3, "gfx_clear");
    /* #1007: argument shape BEFORE the renderer check, the [135] rule. The
     * stand-in is the same null the no-window path answers, so a guard
     * placed after it would be unreachable in exactly the environment
     * (headless CI, no window opened) where the suite runs. */
    int shaped = (arg && arg->type == VAL_LIST && arg->data.list.count >= 3);
    /* A wrong SHAPE is the COERCION shape here, not a stand-in one: an
     * unusable argument fell through to r = g = b = 0 and the buffer WAS
     * cleared, to black. STRICT_REQUIRE refuses it: since #2502 it raises
     * type_mismatch in every EIGS_STRICT state, so nothing is cleared. */
    STRICT_REQUIRE(!shaped && arg && arg->type != VAL_NULL,
                   "gfx_clear", "[number r, number g, number b] or null");
    /* A wrong ELEMENT TYPE is different: the read itself is the union pun,
     * so ARG_GUARD raises type_mismatch before it, in every EIGS_STRICT
     * state (#2502). */
    ARG_GUARD(shaped && !gfx_nums(arg, 0, 3),
              "gfx_clear", "[number r, number g, number b]", make_null());
    int colour[4] = {0, 0, 0, 255};
    if (shaped && !gfx_colour(arg, 0, 0, colour, __func__)) return make_null();
    if (!g_renderer) return make_null(); /* no renderer; null is the result on every path. */
    gfx_draw_colour(colour, 255);
    p_SDL_RenderClear(g_renderer);
    return make_null(); /* graphics commands return null. */
}

/* gfx_blend_mode of mode */
Value* builtin_gfx_blend_mode(Value *arg) {
    if (reject_nul_args(arg, 0, 1, "gfx_blend_mode")) return make_null();
    ARG_GUARD(!arg || arg->type != VAL_STR, "gfx_blend_mode", "a string mode", make_null());
    int mode;
    if (strcmp(arg->data.str, "alpha") == 0) mode = MY_SDL_BLENDMODE_BLEND;
    else if (strcmp(arg->data.str, "add") == 0) mode = MY_SDL_BLENDMODE_ADD;
    else if (strcmp(arg->data.str, "none") == 0) mode = MY_SDL_BLENDMODE_NONE;
    else {
        rt_error(EK_VALUE, 0, "gfx_blend_mode: expected alpha, add or none");
        return make_null();
    }
    if (g_renderer && p_SDL_SetRenderDrawBlendMode(g_renderer, mode) < 0)
        rt_error(EK_IO, 0, "gfx_blend_mode: %s", p_SDL_GetError());
    return make_null(); /* graphics commands return null. */
}

/* SDL_RenderCopy reads the texture's blend mode, independently of the
 * renderer setting used for primitives. Copy that setting on each draw,
 * including draws that reuse the cached framebuffer texture. */
static int gfx_texture_blend(SDL_Texture *texture, const char *who) {
    int mode;
    if (p_SDL_GetRenderDrawBlendMode(g_renderer, &mode) < 0 ||
        p_SDL_SetTextureBlendMode(texture, mode) < 0) {
        rt_error(EK_IO, 0, "%s: cannot set texture blend mode: %s", who, p_SDL_GetError());
        return 0;
    }
    return 1;
}

/* The decoder owns parsing, transforms, CRC checks and row allocation.
 * Our read callback supplies bytes from the traceable file boundary.
 * These are the public libpng 1.6 opaque-pointer entry points. */
typedef struct {
    const Uint8 *data;
    size_t left;
    jmp_buf fail;
} ImageInput;

static void *png_lib;
static void *(*png_get_error_ptr)(void *);
static void *(*png_create_read_struct)(const char *, void *, void (*)(void *, const char *),
                                       void (*)(void *, const char *));
static void *(*png_create_info_struct)(void *);
static void (*png_destroy_read_struct)(void **, void **, void **);
static void (*png_set_read_fn)(void *, void *, void (*)(void *, Uint8 *, size_t));
static void (*png_set_crc_action)(void *, int, int);
static void (*png_set_user_limits)(void *, Uint32, Uint32);
static void (*png_read_png)(void *, void *, int, void *);
static Uint32 (*png_get_image_width)(void *, void *);
static Uint32 (*png_get_image_height)(void *, void *);
static Uint8 (*png_get_channels)(void *, void *);
static Uint8 **(*png_get_rows)(void *, void *);

static int load_png(void) {
    if (png_lib) return 1;
    png_lib = dlopen("libpng16.so.16", RTLD_LOCAL | RTLD_LAZY);
    if (!png_lib) png_lib = dlopen("libpng16.16.dylib", RTLD_LOCAL | RTLD_LAZY);
    if (!png_lib) return 0;
#define PNG_API(fn) do { if (!(fn = dlsym(png_lib, #fn))) goto missing; } while (0)
    PNG_API(png_get_error_ptr);
    PNG_API(png_create_read_struct);
    PNG_API(png_create_info_struct);
    PNG_API(png_destroy_read_struct);
    PNG_API(png_set_read_fn);
    PNG_API(png_set_crc_action);
    PNG_API(png_set_user_limits);
    PNG_API(png_read_png);
    PNG_API(png_get_image_width);
    PNG_API(png_get_image_height);
    PNG_API(png_get_channels);
    PNG_API(png_get_rows);
#undef PNG_API
    return 1;
missing:
    dlclose(png_lib);
    png_lib = NULL;
    return 0;
}

static void image_error(void *reader, const char *message) {
    (void)message;
    ImageInput *input = png_get_error_ptr(reader);
    longjmp(input->fail, 1);
}

static void image_read(void *reader, Uint8 *dst, size_t length) {
    ImageInput *input = png_get_error_ptr(reader);
    if (length > input->left) image_error(reader, "short read");
    memcpy(dst, input->data, length);
    input->data += length;
    input->left -= length;
}

#define IMAGE_LIMIT 4096
static Uint32 *image_pixels(ImageInput *input, int *w, int *h) {
    if (setjmp(input->fail)) return NULL;
    void *reader = png_create_read_struct("1.6.0", input, image_error, NULL);
    if (!reader) return NULL;
    void *info = png_create_info_struct(reader);
    /* Both pointers stay unchanged across a decoder error. Release the
     * decoder and all of its partial rows before reporting the error. */
    if (!info) {
        png_destroy_read_struct(&reader, NULL, NULL);
        return NULL;
    }
    if (setjmp(input->fail)) {
        png_destroy_read_struct(&reader, &info, NULL);
        return NULL;
    }
    png_set_read_fn(reader, input, image_read);
    png_set_user_limits(reader, IMAGE_LIMIT, IMAGE_LIMIT);
    png_set_crc_action(reader, 1, 1); /* PNG_CRC_ERROR_QUIT for both classes */
    png_read_png(reader, info, 0x0001 | 0x0010 | 0x2000, NULL); /* STRIP_16 | EXPAND | GRAY_TO_RGB */
    *w = EIGS_NARROW(int, png_get_image_width(reader, info));
    *h = EIGS_NARROW(int, png_get_image_height(reader, info));
    int channels = png_get_channels(reader, info);
    Uint8 **rows = png_get_rows(reader, info);
    if (!rows || (channels != 3 && channels != 4)) image_error(reader, "unsupported layout");
    Uint32 *pixels = xmalloc_array(EIGS_NARROW(size_t, *w) * *h, sizeof *pixels);
    for (int y = 0; y < *h; y++) {
        const Uint8 *p = rows[y];
        for (int x = 0; x < *w; x++, p += channels) {
            Uint32 alpha = channels == 4 ? p[3] : 255;
            pixels[y * *w + x] = (alpha << 24) | (p[0] << 16) | (p[1] << 8) | p[2];
        }
    }
    png_destroy_read_struct(&reader, &info, NULL);
    return pixels;
}

typedef struct GfxImage {
    struct GfxImage *next;
    SDL_Texture *texture;
    int w, h;
    char name[40];
} GfxImage;


static GfxImage **image_link(Value *handle) {
    GfxImage **link = &images;
    while (*link && strcmp((*link)->name, handle->data.str)) link = &(*link)->next;
    return link;
}

static void release_image(GfxImage **link) {
    GfxImage *image = *link;
    *link = image->next;
    p_SDL_DestroyTexture(image->texture);
    free(image);
}

static int image_ready(const char *who) {
    if (g_renderer && p_SDL_CreateTexture && p_SDL_DestroyTexture && p_SDL_UpdateTexture &&
        p_SDL_RenderCopyEx && p_SDL_SetTextureAlphaMod) return 1;
    rt_error(EK_IO, 0, "%s: requires an open SDL2 renderer with texture support", who);
    return 0;
}

#define IMAGE_PREFIX "@gfx-image:"
static int is_image_handle(const Value *value) {
    return value && value->type == VAL_STR &&
           !strncmp(value->data.str, IMAGE_PREFIX, sizeof IMAGE_PREFIX - 1);
}

static Value *image_name(void) {
    TRACE_NONDET_TAKE("gfx_image_handle");
    static uint64_t next_id;
    char name[40];
    snprintf(name, sizeof name, IMAGE_PREFIX "%llu", (unsigned long long)++next_id);
    TRACE_NONDET_RECORD("gfx_image_handle", make_str(name));
}

/* Consumes pixels. Publish only fully uploaded textures. */
static Value *upload_image(Uint32 *pixels, int w, int h) {
    SDL_Texture *texture = p_SDL_CreateTexture(g_renderer, MY_SDL_PIXELFORMAT_ARGB8888, 0, w, h);
    int ok = texture && p_SDL_UpdateTexture(texture, NULL, pixels, w * 4) == 0;
    free(pixels);
    if (!ok) {
        if (texture) p_SDL_DestroyTexture(texture);
        rt_error(EK_IO, 0, "image upload failed: %s", p_SDL_GetError());
        return make_null();
    }
    Value *name = image_name();
    if (!is_image_handle(name) ||
        strlen(name->data.str) >= sizeof images->name || *image_link(name)) {
        p_SDL_DestroyTexture(texture);
        if (name) val_decref(name);
        if (!g_has_error) rt_error(EK_IO, 0, "invalid replay image handle");
        return make_null();
    }
    GfxImage *image = xmalloc(sizeof *image);
    image->texture = texture;
    image->w = w;
    image->h = h;
    memcpy(image->name, name->data.str, strlen(name->data.str) + 1);
    image->next = images;
    images = image;
    return name;
}

/* gfx_image_load of path — load a PNG into a texture */
Value* builtin_gfx_image_load(Value *arg) {
    if (reject_nul_args(arg, 0, 1, "gfx_image_load")) return make_null();
    ARG_GUARD(!arg || arg->type != VAL_STR, "gfx_image_load", "a PNG path", make_null());
    GFX_LOCK();
    if (!image_ready("gfx_image_load")) return make_null();
    if (!load_png()) {
        rt_error(EK_IO, 0, "gfx_image_load: libpng 1.6 unavailable");
        return make_null();
    }
    int count;
    Uint8 *bytes = gfx_file_bytes(arg, &count, "gfx_image_load");
    if (!bytes) return make_null();
    ImageInput input = {.data = bytes, .left = EIGS_NARROW(size_t, count)};
    int w, h;
    Uint32 *pixels = image_pixels(&input, &w, &h);
    free(bytes);
    if (!pixels) {
        rt_error(EK_VALUE, 0, "gfx_image_load: invalid PNG or dimensions above 4096");
        return make_null();
    }
    return upload_image(pixels, w, h);
}

/* gfx_image_capture of [x, y, width, height] — copy the current framebuffer region */
Value* builtin_gfx_image_capture(Value *arg) {
    STRICT_LIST_MAX(arg, 4, "gfx_image_capture");
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count != 4 || !gfx_nums(arg, 0, 4),
              "gfx_image_capture", "[x, y, width, height]", make_null());
    int64_t x, y, w, h;
    if (!eigs_list_int_range(arg, 0, 0, INT_MAX, &x, __func__) ||
        !eigs_list_int_range(arg, 1, 0, INT_MAX, &y, __func__) ||
        !eigs_list_int_range(arg, 2, 1, IMAGE_LIMIT, &w, __func__) ||
        !eigs_list_int_range(arg, 3, 1, IMAGE_LIMIT, &h, __func__)) return make_null();
    GFX_LOCK();
    if (!image_ready("gfx_image_capture")) return make_null();
    EigsRect area = gfx_drawable();
    if (x + w > area.w || y + h > area.h) {
        rt_error(EK_VALUE, 0, "gfx_image_capture: rectangle outside the framebuffer");
        return make_null();
    }
    SDL_Rect rect = {EIGS_NARROW(int, x), EIGS_NARROW(int, y), EIGS_NARROW(int, w), EIGS_NARROW(int, h)};
    Uint32 *pixels = xmalloc_array(EIGS_NARROW(size_t, w*h), sizeof *pixels);
    if (!p_SDL_RenderReadPixels ||
        p_SDL_RenderReadPixels(g_renderer, &rect, MY_SDL_PIXELFORMAT_ARGB8888, pixels, rect.w * 4)) {
        free(pixels);
        rt_error(EK_IO, 0, "gfx_image_capture: framebuffer read failed");
        return make_null();
    }
    return upload_image(pixels, rect.w, rect.h);
}

/* gfx_image_size of image — return [width, height] */
Value* builtin_gfx_image_size(Value *arg) {
    if (reject_nul_args(arg, 0, 1, "gfx_image_size")) return make_null();
    ARG_GUARD(!is_image_handle(arg), "gfx_image_size", "an image handle", make_null());
    GFX_LOCK();
    GfxImage *image = *image_link(arg);
    if (!image) {
        rt_error(EK_VALUE, 0, "gfx_image_size: closed or unknown image");
        return make_null();
    }
    Value *out = make_list(2);
    list_append_owned(out, make_int(image->w));
    list_append_owned(out, make_int(image->h));
    return out;
}

/* gfx_image_free of image — release a texture */
Value* builtin_gfx_image_free(Value *arg) {
    if (reject_nul_args(arg, 0, 1, "gfx_image_free")) return make_null();
    ARG_GUARD(!is_image_handle(arg), "gfx_image_free", "an image handle", make_null());
    GFX_LOCK();
    GfxImage **link = image_link(arg);
    if (*link) release_image(link);
    else rt_error(EK_VALUE, 0, "gfx_image_free: closed or unknown image");
    return make_null();
}

/* gfx_image_draw of [image, x, y, width, height, alpha, degrees] — scale and rotate a texture */
Value* builtin_gfx_image_draw(Value *arg) {
    STRICT_LIST_MAX(arg, 7, "gfx_image_draw");
    if (reject_nul_args(arg, 0, 8, "gfx_image_draw")) return make_null();
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count != 7 ||
              !is_image_handle(list_get_ref(arg, 0)) || !gfx_nums(arg, 1, 7),
              "gfx_image_draw", "[image, x, y, width, height, alpha, degrees]", make_null());
    int64_t x, y, w, h;
    int alpha;
    /* Bound SDL's software rotation surface as well as the source texture. */
    if (!eigs_list_int_range(arg, 1, -65536, 65536, &x, __func__) ||
        !eigs_list_int_range(arg, 2, -65536, 65536, &y, __func__) ||
        !eigs_list_int_range(arg, 3, 1, IMAGE_LIMIT, &w, __func__) ||
        !eigs_list_int_range(arg, 4, 1, IMAGE_LIMIT, &h, __func__) ||
        !eigs_list_bounded(arg, 5, 0, 255, &alpha, __func__)) return make_null();
    double angle = eigs_list_float(arg, 6, __func__);
    if (g_has_error) return make_null();
    GFX_LOCK();
    GfxImage *image = *image_link(list_get_ref(arg, 0));
    if (!image) {
        rt_error(EK_VALUE, 0, "gfx_image_draw: closed or unknown image");
        return make_null();
    }
    SDL_Rect dst = {EIGS_NARROW(int, x), EIGS_NARROW(int, y), EIGS_NARROW(int, w), EIGS_NARROW(int, h)};
    if (!gfx_texture_blend(image->texture, "gfx_image_draw")) return make_null();
    if (p_SDL_SetTextureAlphaMod(image->texture, EIGS_NARROW(Uint8, alpha)) ||
        p_SDL_RenderCopyEx(g_renderer, image->texture, NULL, &dst, fmod(angle, 360), NULL, 0))
        rt_error(EK_IO, 0, "gfx_image_draw: %s", p_SDL_GetError());
    return make_null();
}

/* gfx_close of null */
Value* builtin_gfx_close(Value *arg) {
    REQUIRE_NO_ARG(arg, "gfx_close");
    GFX_LOCK();
    watch_drag_press(0);
    memset(&g_drag, 0, sizeof(g_drag));
    /* Release every texture while its renderer and SDL entry points are live. */
    while (images) release_image(&images);
    ttf_teardown();
    if (g_music && p_Mix_FreeMusic) { p_Mix_HaltMusic(); p_Mix_FreeMusic(g_music); g_music = NULL; }
    if (g_mixer_open && p_Mix_CloseAudio) { p_Mix_CloseAudio(); g_mixer_open = 0; }
    if (g_mixer_lib) {
        if (p_Mix_Quit) p_Mix_Quit();
        dlclose(g_mixer_lib);
        g_mixer_lib = NULL;
    }
    if (g_fb_texture && p_SDL_DestroyTexture) { p_SDL_DestroyTexture(g_fb_texture); g_fb_texture = NULL; g_fb_w = 0; g_fb_h = 0; }
    if (g_audio_device) { p_SDL_CloseAudioDevice(g_audio_device); g_audio_device = 0; }
    if (g_capture_device) { p_SDL_CloseAudioDevice(g_capture_device); g_capture_device = 0; }
    if (g_renderer) { p_SDL_DestroyRenderer(g_renderer); g_renderer = NULL; }
    if (g_window) { p_SDL_DestroyWindow(g_window); g_window = NULL; }
    if (g_sdl_lib) {
        p_SDL_Quit();
        dlclose(g_sdl_lib);
        g_sdl_lib = NULL;
    }
    return make_null();
}


/* gfx_rect of [x, y, w, h, r, g, b] or [x, y, w, h, r, g, b, a] */
Value* builtin_gfx_rect(Value *arg) {
    STRICT_LIST_MAX(arg, 8, "gfx_rect");
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count < 7
              || !gfx_nums(arg, 0, 8),
              "gfx_rect",
              "[number x, number y, number w, number h, number r, number g, number b] and an optional number alpha",
              make_null());
    int colour[4];
    if (!gfx_colour(arg, 4, 1, colour, __func__)) return make_null();
    EigsRect area = gfx_drawable(); EigsShape shape;
    if (!eigs_geom_shape(arg, 0, EIGS_RECT, &area, &shape, __func__)) return make_null();
    if (!g_renderer || shape.empty) return make_null(); /* empty visible intersection draws nothing. */
    gfx_draw_colour(colour, colour[3]);
    gfx_fill_shape(&shape);
    return make_null(); /* graphics commands return null. */
}

typedef struct { double x, y; } PolygonPoint;

static int polygon_compare_x(const void *a, const void *b) {
    double left = *(const double *)a, right = *(const double *)b;
    return (left > right) - (left < right);
}

/* Clip each horizontal span before passing it to SDL. A fixed batch bounds
 * scratch space independently of polygon area. Give each triangle its own
 * indices: SDL2's software renderer merges shared-index quads into rectangle
 * fills that force alpha blending, even in add and none modes. */
#define POLYGON_BATCH_VERTICES (6 * 64)
static int polygon_submit(SDL_Vertex *vertices, const int *indices, int count) {
    if (p_SDL_RenderGeometry(g_renderer, NULL, vertices, count, indices, count) < 0) {
        rt_error(EK_IO, 0, "gfx_polygon: SDL_RenderGeometry: %s", p_SDL_GetError());
        return 0;
    }
    return 1;
}

static void polygon_fill(const PolygonPoint *points, int count, SDL_Color colour,
                         EigsRect area, int top, int bottom) {
    double *crossings = xmalloc_array(count, sizeof *crossings);
    SDL_Vertex *vertices = xmalloc_array(POLYGON_BATCH_VERTICES, sizeof *vertices);
    int indices[POLYGON_BATCH_VERTICES];
    for (int i = 0; i < POLYGON_BATCH_VERTICES; ++i) indices[i] = i;
    int used = 0;
    for (int row = top; row < bottom; ++row) {
        /* A half-open y interval counts each shared endpoint once. Sample
         * pixel centres, including a bottom tie, for Q7 half-up edges. */
        double y = row + 0.5;
        int n = 0;
        PolygonPoint a = points[count - 1];
        for (int i = 0; i < count; ++i) {
            PolygonPoint b = points[i];
            if ((a.y < y) != (b.y < y)) {
                double edge[] = {a.x, a.y, b.x, b.y};
                double x = a.x == b.x ? round(a.x) : eigs_geom_intersection(edge, 1, y, 1);
                crossings[n++] = fmax(0, fmin(area.w, x));
            }
            a = b;
        }
        /* Pair crossings by parity, even when edges cross each other.
         * Clipping and rounding are monotone and preserve that order. */
        if (n > 2) qsort(crossings, n, sizeof *crossings, polygon_compare_x);
        for (int i = 0; i + 1 < n; i += 2) {
            float left = (float)crossings[i], right = (float)crossings[i+1];
            if (n == 2 && left > right) {
                float tmp = left;
                left = right;
                right = tmp;
            }
            if (left >= right) continue;
            float y0 = (float)row, y1 = (float)(row + 1);
            vertices[used++] = (SDL_Vertex){{left, y0}, colour, {0, 0}};
            vertices[used++] = (SDL_Vertex){{right, y0}, colour, {0, 0}};
            vertices[used++] = (SDL_Vertex){{right, y1}, colour, {0, 0}};
            vertices[used++] = (SDL_Vertex){{left, y0}, colour, {0, 0}};
            vertices[used++] = (SDL_Vertex){{right, y1}, colour, {0, 0}};
            vertices[used++] = (SDL_Vertex){{left, y1}, colour, {0, 0}};
            if (used == POLYGON_BATCH_VERTICES) {
                if (!polygon_submit(vertices, indices, used)) goto done;
                used = 0;
            }
        }
    }
    if (used) polygon_submit(vertices, indices, used);
done:
    free(vertices);
    free(crossings);
}

/* gfx_polygon of [vertices, r, g, b] or [vertices, r, g, b, a] */
Value* builtin_gfx_polygon(Value *arg) {
    STRICT_LIST_MAX(arg, 5, "gfx_polygon");
    Value *vertices = arg && arg->type == VAL_LIST && arg->data.list.count >= 4
                    ? list_get_ref(arg, 0) : NULL;
    ARG_GUARD(!vertices || vertices->type != VAL_LIST || !gfx_nums(arg, 1, 5),
              "gfx_polygon", "[vertices, r, g, b] and an optional alpha", make_null());
    int colour[4];
    if (!gfx_colour(arg, 1, 1, colour, __func__)) return make_null();
    int count = vertices->data.list.count;
    for (int i = 0; i < count; ++i) {
        Value *pair = list_get_ref(vertices, i);
        ARG_GUARD(!pair || pair->type != VAL_LIST || pair->data.list.count != 2
                  || !gfx_nums(pair, 0, 2), "gfx_polygon",
                  "each vertex to be [number x, number y]", make_null());
    }
    if (!count) return make_null(); /* no vertices. */
    PolygonPoint *points = xmalloc_array(count, sizeof *points);
    double top = INFINITY, bottom = -INFINITY;
    for (int i = 0; i < count; ++i) {
        Value *pair = list_get_ref(vertices, i);
        points[i].x = eigs_list_float(pair, 0, __func__);
        if (g_has_error) goto done;
        points[i].y = eigs_list_float(pair, 1, __func__);
        if (g_has_error) goto done;
        top = fmin(top, points[i].y);
        bottom = fmax(bottom, points[i].y);
    }
    if (count < 3 || !g_renderer) goto done;
    if (!p_SDL_RenderGeometry) {
        rt_error(EK_IO, 0, "gfx_polygon: SDL_RenderGeometry unavailable (requires SDL 2.0.18 or newer)");
        goto done;
    }
    EigsRect area = gfx_drawable();
    if (area.w <= 0 || area.h <= 0) goto done;
    int first, end;
    if (!FLOAT_TO_INT_ROUND_CLAMP_BETWEEN(top, int, 0, area.h, &first)
        || !FLOAT_TO_INT_ROUND_CLAMP_BETWEEN(bottom, int, 0, area.h, &end)) goto done;
    SDL_Color rgba = {EIGS_NARROW(Uint8, colour[0]), EIGS_NARROW(Uint8, colour[1]), EIGS_NARROW(Uint8, colour[2]), EIGS_NARROW(Uint8, colour[3])};
    if (first < end) polygon_fill(points, count, rgba, area, first, end);
done:
    free(points);
    return make_null(); /* graphics commands return null. */
}

/* gfx_line of [x1, y1, x2, y2, r, g, b] or [..., a] */
Value* builtin_gfx_line(Value *arg) {
    STRICT_LIST_MAX(arg, 8, "gfx_line");
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count < 7
              || !gfx_nums(arg, 0, 8),
              "gfx_line",
              "[number x1, number y1, number x2, number y2, number r, number g, number b] and an optional number alpha",
              make_null());
    int colour[4];
    if (!gfx_colour(arg, 4, 1, colour, __func__)) return make_null();
    EigsRect area = gfx_drawable(); EigsShape shape;
    if (!eigs_geom_shape(arg, 0, EIGS_LINE, &area, &shape, __func__)) return make_null();
    if (!g_renderer || shape.empty) return make_null(); /* no visible segment. */
    gfx_draw_colour(colour, colour[3]);
    p_SDL_RenderDrawLine(g_renderer, shape.x, shape.y, shape.x2, shape.y2);
    return make_null(); /* graphics commands return null. */
}

/* gfx_point of [x, y, r, g, b] or [..., a] */
Value* builtin_gfx_point(Value *arg) {
    STRICT_LIST_MAX(arg, 6, "gfx_point");
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count < 5
              || !gfx_nums(arg, 0, 6),
              "gfx_point", "[number x, number y, number r, number g, number b] and an optional number alpha",
              make_null());
    int colour[4];
    if (!gfx_colour(arg, 2, 1, colour, __func__)) return make_null();
    EigsRect area = gfx_drawable(); EigsShape shape;
    if (!eigs_geom_shape(arg, 0, EIGS_POINT, &area, &shape, __func__)) return make_null();
    if (!g_renderer || shape.empty) return make_null(); /* an outside point draws nothing. */
    gfx_draw_colour(colour, colour[3]);
    p_SDL_RenderDrawPoint(g_renderer, shape.x, shape.y);
    return make_null(); /* graphics commands return null. */
}

/* gfx_circle of [cx, cy, radius, r, g, b] or [..., a] — filled circle via midpoint */
Value* builtin_gfx_circle(Value *arg) {
    STRICT_LIST_MAX(arg, 7, "gfx_circle");
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count < 6
              || !gfx_nums(arg, 0, 7),
              "gfx_circle",
              "[number cx, number cy, number radius, number r, number g, number b] and an optional number alpha",
              make_null());
    int colour[4];
    if (!gfx_colour(arg, 3, 1, colour, __func__)) return make_null();
    EigsRect area = gfx_drawable(); EigsShape shape;
    if (!eigs_geom_shape(arg, 0, EIGS_CIRCLE, &area, &shape, __func__)) return make_null();
    if (!g_renderer || shape.empty) return make_null(); /* no visible bounding box. */
    gfx_draw_colour(colour, colour[3]);
    long double cx = shape.raw[0], cy = shape.raw[1], radius = shape.raw[2];
    for (int row = shape.y; row < shape.y + shape.h; ++row) {
        /* Keep the visible row term after subtracting a far-away centre:
         * cy==r==1e308 still has a wide chord at y=1, not a zero chord. */
        long double near = cy >= row ? (radius-cy)+row : (radius+cy)-row;
        if (near < 0) continue;
        long double dy = fabsl((long double)row-cy);
        /* The chord is <=radius, even when r+dy or r*r overflows.
         * Keep near's cancellation-safe value and factor the square root. */
        long double dx = radius == 0 ? 0 :
            fminl(radius, sqrtl(near)*sqrtl(radius)*sqrtl(1+fminl(1,dy/radius)));
        EigsShape span;
        if (!gfx_edges_ld(cx-dx, row, cx+dx+1, row+1, &area, &span, __func__)) return make_null();
        gfx_fill_shape(&span);
    }
    return make_null(); /* graphics commands return null. */
}

/* gfx_rrect of [x, y, w, h, radius, r, g, b] or [..., a]
 * Filled rounded rectangle. Draws corner arcs via scanlines + rects for body. */
Value* builtin_gfx_rrect(Value *arg) {
    STRICT_LIST_MAX(arg, 9, "gfx_rrect");
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count < 8
              || !gfx_nums(arg, 0, 9),
              "gfx_rrect",
              "[number x, number y, number w, number h, number radius, number r, number g, number b] and an optional number alpha",
              make_null());
    int colour[4];
    if (!gfx_colour(arg, 5, 1, colour, __func__)) return make_null();
    EigsRect area = gfx_drawable(); EigsShape shape;
    if (!eigs_geom_shape(arg, 0, EIGS_RRECT, &area, &shape, __func__)) return make_null();
    if (!g_renderer || shape.empty) return make_null(); /* no visible rounded rectangle. */
    gfx_draw_colour(colour, colour[3]);
    long double x = shape.raw[0], y = shape.raw[1];
    long double right = x+shape.raw[2], bottom = y+shape.raw[3];
    long double rad = fminl(fmaxl(0, shape.raw[4]), fminl(shape.raw[2]/2.0L, shape.raw[3]/2.0L));
    for (int row = shape.y; row < shape.y + shape.h; ++row) {
        long double depth = row < y+rad ? row-y : row >= bottom-rad ? (bottom-1)-row : rad;
        depth = fmaxl(0, fminl(rad, depth));
        long double chord = fminl(rad, sqrtl(depth)*sqrtl(2*rad-depth));
        long double inset = rad-chord;
        EigsShape span;
        if (!gfx_edges_ld(x+inset, row, right-inset, row+1, &area, &span, __func__)) return make_null();
        gfx_fill_shape(&span);
    }
    return make_null(); /* graphics commands return null. */
}

/* gfx_clip of [x, y, w, h] — set render clip rectangle.
 * gfx_clip of null — clear clip rectangle. */
Value* builtin_gfx_clip(Value *arg) {
    STRICT_LIST_MAX(arg, 4, "gfx_clip");
    /* `gfx_clip of null` CLEARS the clip and is the documented second call
     * shape, so only a non-null argument is required to be a 4-number
     * rectangle. */
    int clearing = (!arg || arg->type == VAL_NULL);
    ARG_GUARD(!clearing && (arg->type != VAL_LIST || arg->data.list.count < 4
                            || !gfx_nums(arg, 0, 4)),
              "gfx_clip", "[number x, number y, number w, number h] or null",
              make_null());
    EigsRect area = gfx_drawable(); EigsShape shape;
    if (!clearing && !eigs_geom_shape(arg, 0, EIGS_RECT, &area, &shape, __func__)) return make_null();
    if (!g_renderer || !p_SDL_RenderSetClipRect) return make_null(); /* no renderer or optional clip API. */
    if (clearing) p_SDL_RenderSetClipRect(g_renderer, NULL);
    else {
        SDL_Rect clip = {shape.x, shape.y, shape.empty ? 0 : shape.w, shape.empty ? 0 : shape.h};
        p_SDL_RenderSetClipRect(g_renderer, &clip);
    }
    return make_null(); /* graphics commands return null. */
}

/* gfx_read of [x, y] — read back one rendered pixel as [r, g, b].
 * Reads the CURRENT back buffer: call after drawing, before gfx_present
 * (post-present back-buffer contents are undefined under SDL_Renderer).
 * This is the render-decode oracle primitive (#823): a containment claim
 * is proved on real pixels, not on recorded draw calls — the #599 lesson
 * that a stubbed-gfx suite cannot see a C-side defect. Renderer pixels
 * are a nondeterministic input (font rasterisation, driver, backend), so
 * this takes the TAKE/RECORD tape pair like audio_stream_queued.
 * Returns null with no window, no SDL symbol, or a failed read. */
Value* builtin_gfx_read(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "gfx_read");
    /* ABOVE the tape seam, exactly as audio_capture_open's guard is (#1018).
     * An argument's TYPE is deterministic, so a rejected call is not a
     * nondeterministic input and must not touch the tape: placed below
     * TRACE_NONDET_TAKE it would return without recording while replay's
     * TAKE still consumed a record, shifting every later gfx_read and
     * replaying a rejected call as a real pixel. */
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count < 2
              || !gfx_nums(arg, 0, 2),
              "gfx_read", "[number x, number y]", make_null());
    /* Deterministic refusals stay above TAKE, including nonfinite numbers. */
    (void)eigs_list_float(arg, 0, __func__);
    if (g_has_error) return make_null();
    (void)eigs_list_float(arg, 1, __func__);
    if (g_has_error) return make_null();
    TRACE_NONDET_TAKE("gfx_read");
    if (!g_renderer || !p_SDL_RenderReadPixels)
        TRACE_NONDET_RECORD("gfx_read", make_null());
    EigsRect area = gfx_drawable(); EigsShape shape;
    if (!eigs_geom_shape(arg, 0, EIGS_POINT, &area, &shape, __func__)) return make_null();
    if (shape.empty) TRACE_NONDET_RECORD("gfx_read", make_null());
    SDL_Rect rect = {shape.x, shape.y, 1, 1};
    Uint32 px = 0;
    if (p_SDL_RenderReadPixels(g_renderer, &rect, MY_SDL_PIXELFORMAT_ARGB8888, &px, sizeof px) != 0)
        TRACE_NONDET_RECORD("gfx_read", make_null());
    Value *out = make_list(3);
    list_append_owned(out, make_int((px >> 16) & 0xFF));
    list_append_owned(out, make_int((px >> 8) & 0xFF));
    list_append_owned(out, make_int(px & 0xFF));
    TRACE_NONDET_RECORD("gfx_read", out);
}

/* Read packed ARGB as integers, independent of host byte order. Stream
 * one scanline at a time so scratch space does not grow with height. */
static int gfx_dump_frame(const char *dir) {
    int w, h;
    if (!p_SDL_GetRendererOutputSize || !p_SDL_RenderReadPixels ||
        p_SDL_GetRendererOutputSize(g_renderer, &w, &h) != 0 ||
        w <= 0 || h <= 0 || w > INT_MAX / 4) return 0;
    char path[4096];
    int n = snprintf(path, sizeof path, "%s/frame.ppm", dir);
    if (n < 0 || EIGS_NARROW(size_t, n) >= sizeof path) return 0;
    /* A new file only (O_EXCL), with its mode pinned rather than left to
     * 0666 & ~umask (the same rule as xfopen_write). */
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (fd < 0) return 0;
    FILE *out = fdopen(fd, "wb");
    if (!out) { close(fd); remove(path); return 0; }
    Uint32 *row = malloc(EIGS_NARROW(size_t, w) * sizeof *row);
    int ok = row && fprintf(out, "P6\n%d %d\n255\n", w, h) > 0;
    for (int y = 0; ok && y < h; ++y) {
        SDL_Rect rect = {0, y, w, 1};
        if (p_SDL_RenderReadPixels(g_renderer, &rect, MY_SDL_PIXELFORMAT_ARGB8888,
                                   row, w * 4) != 0) {
            ok = 0;
            break;
        }
        /* Left-to-right packing never overwrites the next source pixel. */
        unsigned char *rgb = (unsigned char *)row;
        for (int x = 0; x < w; ++x) {
            Uint32 px = row[x];
            rgb[3*x] = EIGS_NARROW(unsigned char, (px >> 16) & 255);
            rgb[3*x+1] = EIGS_NARROW(unsigned char, (px >> 8) & 255);
            rgb[3*x+2] = EIGS_NARROW(unsigned char, px & 255);
        }
        ok = fwrite(rgb, 3, w, out) == EIGS_NARROW(size_t, w);
    }
    free(row);
    if (fclose(out) != 0) ok = 0;
    if (!ok) remove(path);
    return ok;
}

/* gfx_present of null — flip buffer to screen */
Value* builtin_gfx_present(Value *arg) {
    REQUIRE_NO_ARG(arg, "gfx_present");
    if (g_renderer) {
        /* The capture is a host side effect with an observable failure, and
         * gfx_present records nothing on the tape. It is skipped while a
         * tape records as well as while one replays, so a replay can never
         * take a branch the recording did not (#1717). */
        const char *dir = getenv("EIGS_GFX_DUMP");
        if (dir && *dir && !g_sandbox_active && !g_trace_enabled && !g_replay_enabled &&
            !gfx_dump_frame(dir))
            rt_error(EK_IO, 0, "gfx_present: cannot create frame.ppm in capture directory");
        p_SDL_RenderPresent(g_renderer);
    }
    return make_null(); /* gfx_present answers null on every path -- this is the return value, not a stand-in for a rejected argument */
}

/* Attach keyboard modifier state as shift/ctrl/alt bool dict fields (#1637).
 * KMOD_SHIFT = 0x0003, KMOD_CTRL = 0x00C0, KMOD_ALT = 0x0300.
 * Key events read the mask from keysym.mod; mouse/wheel events (#568)
 * pass SDL_GetModState() — SDL keeps it current at mouse-event time. */
static void poll_set_mods(Value *d, int mod) {
    dict_set_owned(d, "shift", make_bool((mod & 0x03) != 0));
    dict_set_owned(d, "ctrl", make_bool((mod & 0xC0) != 0));
    dict_set_owned(d, "alt", make_bool((mod & 0x300) != 0));
}

static int poll_mod_state(void) {
    return p_SDL_GetModState ? p_SDL_GetModState() : 0;
}

/* SDL buttons are numbered from 1. Only the three primary buttons have
 * independent state in the X11 backend. */
static Uint8 first_mouse_button(Uint32 mask) {
    return (mask & 1u) ? 1 : (mask & 2u) ? 2 : 3;
}

#if defined(__linux__)
/* SDL queues the native ButtonPress before translating it. Use that position
 * and order only for buttons whose previous release never reached SDL. */
static int recover_drag_press(SDL_Event *ev) {
    if (!ev->syswm.msg) return 0;
    X11ButtonMessage msg;
    memcpy(&msg, ev->syswm.msg, sizeof(msg));
    if (msg.subsystem != MY_SDL_SYSWM_X11 || msg.xbutton.type != MY_X_BUTTON_PRESS ||
        msg.xbutton.window != g_drag.window) return 0;
    unsigned int button = msg.xbutton.button;
    if (button < 1 || button > 3 || !(g_drag.stale & (1u << (button - 1)))) return 0;
    memset(ev, 0, sizeof(*ev));
    ev->type = MY_SDL_MOUSEBUTTONDOWN;
    ev->button.button = EIGS_NARROW(Uint8, button);
    ev->button.x = msg.xbutton.x;
    ev->button.y = msg.xbutton.y;
    return 1;
}
#endif

/* X11 drops SDL's mouse grab on focus loss. A release in a different
 * window then never reaches SDL, including the cached motion.state.
 * Keep the interrupted motion until all missing releases have gone out. */
static int poll_drag_event(SDL_Event *ev) {
    if (g_drag.pending.type) {
        *ev = g_drag.pending;
        g_drag.pending.type = 0;
    } else {
        if (!p_SDL_PollEvent(ev)) return 0;
#if defined(__linux__)
        while (g_drag.window && ev->type == MY_SDL_SYSWMEVENT && !recover_drag_press(ev)) {
            if (!p_SDL_PollEvent(ev)) return 0;
        }
#endif
    }

    if (ev->type == MY_SDL_WINDOWEVENT && ev->window.event == MY_SDL_WINDOWEVENT_FOCUS_LOST && g_drag.down) {
        const char *driver = p_SDL_GetCurrentVideoDriver ? p_SDL_GetCurrentVideoDriver() : NULL;
        if (driver && strcmp(driver, "x11") == 0 && p_SDL_GetGlobalMouseState && p_SDL_GetMouseState)
            g_drag.check = g_drag.down;
    }
    /* A held motion may already have a real release behind it. Only
     * reconcile on pointer re-entry. Pump after sampling the server so
     * SDL also sees releases that arrived since the last poll. A button
     * already up in SDL has its own queued event, in the right order. */
    if (g_drag.check && ev->type == MY_SDL_WINDOWEVENT && ev->window.event == MY_SDL_WINDOWEVENT_ENTER) {
        Uint32 up = g_drag.check & ~p_SDL_GetGlobalMouseState(NULL, NULL);
        if (up) p_SDL_PumpEvents();
        g_drag.missing = up & p_SDL_GetMouseState(NULL, NULL);
    }
    if (ev->type == MY_SDL_MOUSEBUTTONDOWN || ev->type == MY_SDL_MOUSEBUTTONUP) {
        int button = ev->button.button;
        if (ev->button.which == UINT32_MAX || button < 1 || button > 3) return 1;
        Uint32 bit = 1u << (button - 1);
        g_drag.check &= ~bit;
        g_drag.missing &= ~bit;
        if (g_drag.stale & bit) {
            g_drag.stale &= ~bit;
            if (!g_drag.stale) watch_drag_press(0);
            /* With no known press, never invent one at the end of a drag. */
            if (ev->type == MY_SDL_MOUSEBUTTONUP) return 0;
        }
        if (ev->type == MY_SDL_MOUSEBUTTONUP) g_drag.down &= ~bit;
        else g_drag.down |= bit;
    }
    if (g_drag.missing && ev->type == MY_SDL_MOUSEMOTION && ev->motion.which != UINT32_MAX) {
        Uint8 button = first_mouse_button(g_drag.missing);
        Uint32 bit = 1u << (button - 1);
        g_drag.down &= ~bit;
        g_drag.check &= ~bit;
        g_drag.missing &= ~bit;
        g_drag.stale |= bit;
        watch_drag_press(1);
        /* Return one release per poll, then deliver this same motion. */
        g_drag.pending = *ev;
        ev->type = MY_SDL_MOUSEBUTTONUP;
        ev->button.button = button;
        /* The release was outside, not on the widget under the returning pointer. */
        ev->button.x = ev->button.y = -1;
    }
    return 1;
}

/* gfx_poll of null — return next event as dict, or null if none.
 * {"type": "keydown", "key": "up"} / {"type": "quit"} /
 * {"type": "mousemove", "x": 100, "y": 200} / etc.
 * Key, mouse, and wheel events all carry shift/ctrl/alt (0/1). */
Value* builtin_gfx_poll(Value *arg) {
    REQUIRE_NO_ARG(arg, "gfx_poll");
    GFX_LOCK();
    if (!g_window) return make_null(); /* no window open means no event queue, which is the same "no event" null this builtin answers for an empty queue */
    SDL_Event ev;
    if (!poll_drag_event(&ev)) return make_null();

    Value *d = make_dict(4);
    switch (ev.type) {
        case MY_SDL_QUIT_EVENT:
            dict_set_owned(d, "type", make_str("quit"));
            break;
        case MY_SDL_KEYDOWN:
            dict_set_owned(d, "type", make_str("keydown"));
            dict_set_owned(d, "key", make_str(scancode_name(ev.key.keysym.scancode)));
            dict_set_owned(d, "scancode", make_int(ev.key.keysym.scancode));
            poll_set_mods(d, ev.key.keysym.mod);
            break;
        case MY_SDL_KEYUP:
            dict_set_owned(d, "type", make_str("keyup"));
            dict_set_owned(d, "key", make_str(scancode_name(ev.key.keysym.scancode)));
            dict_set_owned(d, "scancode", make_int(ev.key.keysym.scancode));
            poll_set_mods(d, ev.key.keysym.mod);
            break;
        case MY_SDL_MOUSEMOTION:
            dict_set_owned(d, "type", make_str("mousemove"));
            dict_set_owned(d, "x", make_int(ev.motion.x));
            dict_set_owned(d, "y", make_int(ev.motion.y));
            poll_set_mods(d, poll_mod_state());
            break;
        case MY_SDL_MOUSEBUTTONDOWN:
            dict_set_owned(d, "type", make_str("mousedown"));
            dict_set_owned(d, "button", make_int(ev.button.button));
            dict_set_owned(d, "x", make_int(ev.button.x));
            dict_set_owned(d, "y", make_int(ev.button.y));
            poll_set_mods(d, poll_mod_state());
            break;
        case MY_SDL_MOUSEBUTTONUP:
            dict_set_owned(d, "type", make_str("mouseup"));
            dict_set_owned(d, "button", make_int(ev.button.button));
            dict_set_owned(d, "x", make_int(ev.button.x));
            dict_set_owned(d, "y", make_int(ev.button.y));
            poll_set_mods(d, poll_mod_state());
            break;
        case MY_SDL_MOUSEWHEEL:
            dict_set_owned(d, "type", make_str("wheel"));
            dict_set_owned(d, "x", make_int(ev.wheel.x));
            dict_set_owned(d, "y", make_int(ev.wheel.y));
            /* #822: x/y are scroll DELTAS. Carry the pointer as mx/my so
             * a consumer can zoom about the cursor without shadowing
             * mousemove (stale before the first motion event). Queried
             * via SDL_GetMouseState — the wheel event's own mouseX/mouseY
             * fields exist only from SDL 2.26 and would widen the
             * hand-declared struct (the #599 misalignment class). */
            if (p_SDL_GetMouseState) {
                int wmx = 0, wmy = 0;
                p_SDL_GetMouseState(&wmx, &wmy);
                dict_set_owned(d, "mx", make_int(wmx));
                dict_set_owned(d, "my", make_int(wmy));
            }
            poll_set_mods(d, poll_mod_state());
            break;
        case MY_SDL_WINDOWEVENT:
            /* SDL_WINDOWEVENT_SIZE_CHANGED = 6 (RESIZED is 5). */
            if (ev.window.event == 6) {
                dict_set_owned(d, "type", make_str("resize"));
                dict_set_owned(d, "w", make_int(ev.window.data1));
                dict_set_owned(d, "h", make_int(ev.window.data2));
            } else {
                /* #1007: `d` is already allocated. Returning without
                 * releasing it leaked 584 bytes / 6 allocations per
                 * uninteresting window event — the only leak `make asan`
                 * surfaced over the gfx corpus, and it is ours, not SDL's. */
                val_decref(d);
                return make_null();  /* an uninteresting window event is "no event", the same null this builtin answers when the queue is empty */
            }
            break;
        default:
            val_decref(d);
            return make_null();  /* an event type this builtin does not decode is "no event", the same null it answers for an empty queue */
    }
    return d;
}

/* gfx_ticks of null — milliseconds since SDL_Init */
Value* builtin_gfx_ticks(Value *arg) {
    REQUIRE_NO_ARG(arg, "gfx_ticks");
    TRACE_NONDET_TAKE("gfx_ticks");
    TRACE_NONDET_RECORD("gfx_ticks",
        make_int(g_sdl_lib ? EIGS_NARROW(int64_t, p_SDL_GetTicks()) : 0));
}

/* gfx_delay of ms */
Value* builtin_gfx_delay(Value *arg) {
    ARG_GUARD(!arg || !val_is_number(arg), "gfx_delay", "number milliseconds",
              make_null());
    int64_t milliseconds;
    if (!eigs_magnitude_arg(arg, 0, UINT32_MAX, &milliseconds, "gfx_delay"))
        return make_null();
    if (g_sdl_lib) p_SDL_Delay(EIGS_NARROW(Uint32, milliseconds));
    return make_null(); /* gfx_delay answers null on every path -- this is the return value, not a stand-in for a rejected argument */
}

/* gfx_title of "new title" */
Value* builtin_gfx_title(Value *arg) {
    if (reject_nul_args(arg, 0, 1, "gfx_title")) return make_null();
    /* Split: the STRING requirement is an argument guard, `!g_window` is
     * environment state and stays soft. */
    ARG_GUARD(!arg || arg->type != VAL_STR, "gfx_title", "string title",
              make_null());
    if (!g_window) return make_null();  /* no window open: gfx_title answers null on every path -- the return value, not a rejected-argument stand-in */
    gfx_set_window_title(arg->data.str);
    return make_null(); /* gfx_title answers null on every path -- this is the return value, not a stand-in for a rejected argument */
}

/* 5x7 bitmap font — printable ASCII 32..126 */
static const unsigned char font5x7[95][7] = {
    {0x00,0x00,0x00,0x00,0x00,0x00,0x00}, /* ' ' */
    {0x04,0x04,0x04,0x04,0x04,0x00,0x04}, /* '!' */
    {0x0A,0x0A,0x0A,0x00,0x00,0x00,0x00}, /* '"' */
    {0x0A,0x0A,0x1F,0x0A,0x1F,0x0A,0x0A}, /* '#' */
    {0x04,0x0F,0x14,0x0E,0x05,0x1E,0x04}, /* '$' */
    {0x18,0x19,0x02,0x04,0x08,0x13,0x03}, /* '%' */
    {0x0C,0x12,0x14,0x08,0x15,0x12,0x0D}, /* '&' */
    {0x04,0x04,0x08,0x00,0x00,0x00,0x00}, /* ''' */
    {0x02,0x04,0x08,0x08,0x08,0x04,0x02}, /* '(' */
    {0x08,0x04,0x02,0x02,0x02,0x04,0x08}, /* ')' */
    {0x00,0x04,0x15,0x0E,0x15,0x04,0x00}, /* '*' */
    {0x00,0x04,0x04,0x1F,0x04,0x04,0x00}, /* '+' */
    {0x00,0x00,0x00,0x00,0x04,0x04,0x08}, /* ',' */
    {0x00,0x00,0x00,0x1F,0x00,0x00,0x00}, /* '-' */
    {0x00,0x00,0x00,0x00,0x00,0x00,0x04}, /* '.' */
    {0x00,0x01,0x02,0x04,0x08,0x10,0x00}, /* '/' */
    {0x0E,0x11,0x13,0x15,0x19,0x11,0x0E}, /* '0' */
    {0x04,0x0C,0x04,0x04,0x04,0x04,0x0E}, /* '1' */
    {0x0E,0x11,0x01,0x02,0x04,0x08,0x1F}, /* '2' */
    {0x1F,0x02,0x04,0x02,0x01,0x11,0x0E}, /* '3' */
    {0x02,0x06,0x0A,0x12,0x1F,0x02,0x02}, /* '4' */
    {0x1F,0x10,0x1E,0x01,0x01,0x11,0x0E}, /* '5' */
    {0x06,0x08,0x10,0x1E,0x11,0x11,0x0E}, /* '6' */
    {0x1F,0x01,0x02,0x04,0x08,0x08,0x08}, /* '7' */
    {0x0E,0x11,0x11,0x0E,0x11,0x11,0x0E}, /* '8' */
    {0x0E,0x11,0x11,0x0F,0x01,0x02,0x0C}, /* '9' */
    {0x00,0x00,0x04,0x00,0x04,0x00,0x00}, /* ':' */
    {0x00,0x00,0x04,0x00,0x04,0x04,0x08}, /* ';' */
    {0x02,0x04,0x08,0x10,0x08,0x04,0x02}, /* '<' */
    {0x00,0x00,0x1F,0x00,0x1F,0x00,0x00}, /* '=' */
    {0x08,0x04,0x02,0x01,0x02,0x04,0x08}, /* '>' */
    {0x0E,0x11,0x01,0x02,0x04,0x00,0x04}, /* '?' */
    {0x0E,0x11,0x17,0x15,0x17,0x10,0x0E}, /* '@' */
    {0x0E,0x11,0x11,0x1F,0x11,0x11,0x11}, /* 'A' */
    {0x1E,0x11,0x11,0x1E,0x11,0x11,0x1E}, /* 'B' */
    {0x0E,0x11,0x10,0x10,0x10,0x11,0x0E}, /* 'C' */
    {0x1C,0x12,0x11,0x11,0x11,0x12,0x1C}, /* 'D' */
    {0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F}, /* 'E' */
    {0x1F,0x10,0x10,0x1E,0x10,0x10,0x10}, /* 'F' */
    {0x0E,0x11,0x10,0x17,0x11,0x11,0x0F}, /* 'G' */
    {0x11,0x11,0x11,0x1F,0x11,0x11,0x11}, /* 'H' */
    {0x0E,0x04,0x04,0x04,0x04,0x04,0x0E}, /* 'I' */
    {0x07,0x02,0x02,0x02,0x02,0x12,0x0C}, /* 'J' */
    {0x11,0x12,0x14,0x18,0x14,0x12,0x11}, /* 'K' */
    {0x10,0x10,0x10,0x10,0x10,0x10,0x1F}, /* 'L' */
    {0x11,0x1B,0x15,0x15,0x11,0x11,0x11}, /* 'M' */
    {0x11,0x19,0x15,0x13,0x11,0x11,0x11}, /* 'N' */
    {0x0E,0x11,0x11,0x11,0x11,0x11,0x0E}, /* 'O' */
    {0x1E,0x11,0x11,0x1E,0x10,0x10,0x10}, /* 'P' */
    {0x0E,0x11,0x11,0x11,0x15,0x12,0x0D}, /* 'Q' */
    {0x1E,0x11,0x11,0x1E,0x14,0x12,0x11}, /* 'R' */
    {0x0F,0x10,0x10,0x0E,0x01,0x01,0x1E}, /* 'S' */
    {0x1F,0x04,0x04,0x04,0x04,0x04,0x04}, /* 'T' */
    {0x11,0x11,0x11,0x11,0x11,0x11,0x0E}, /* 'U' */
    {0x11,0x11,0x11,0x11,0x11,0x0A,0x04}, /* 'V' */
    {0x11,0x11,0x11,0x15,0x15,0x1B,0x11}, /* 'W' */
    {0x11,0x11,0x0A,0x04,0x0A,0x11,0x11}, /* 'X' */
    {0x11,0x11,0x0A,0x04,0x04,0x04,0x04}, /* 'Y' */
    {0x1F,0x01,0x02,0x04,0x08,0x10,0x1F}, /* 'Z' */
    {0x0E,0x08,0x08,0x08,0x08,0x08,0x0E}, /* '[' */
    {0x00,0x10,0x08,0x04,0x02,0x01,0x00}, /* '\' */
    {0x0E,0x02,0x02,0x02,0x02,0x02,0x0E}, /* ']' */
    {0x04,0x0A,0x11,0x00,0x00,0x00,0x00}, /* '^' */
    {0x00,0x00,0x00,0x00,0x00,0x00,0x1F}, /* '_' */
    {0x08,0x04,0x02,0x00,0x00,0x00,0x00}, /* '`' */
    {0x00,0x00,0x0E,0x01,0x0F,0x11,0x0F}, /* 'a' */
    {0x10,0x10,0x16,0x19,0x11,0x11,0x1E}, /* 'b' */
    {0x00,0x00,0x0E,0x10,0x10,0x11,0x0E}, /* 'c' */
    {0x01,0x01,0x0D,0x13,0x11,0x11,0x0F}, /* 'd' */
    {0x00,0x00,0x0E,0x11,0x1F,0x10,0x0E}, /* 'e' */
    {0x06,0x09,0x08,0x1C,0x08,0x08,0x08}, /* 'f' */
    {0x00,0x0F,0x11,0x11,0x0F,0x01,0x0E}, /* 'g' */
    {0x10,0x10,0x16,0x19,0x11,0x11,0x11}, /* 'h' */
    {0x04,0x00,0x0C,0x04,0x04,0x04,0x0E}, /* 'i' */
    {0x02,0x00,0x06,0x02,0x02,0x12,0x0C}, /* 'j' */
    {0x10,0x10,0x12,0x14,0x18,0x14,0x12}, /* 'k' */
    {0x0C,0x04,0x04,0x04,0x04,0x04,0x0E}, /* 'l' */
    {0x00,0x00,0x1A,0x15,0x15,0x11,0x11}, /* 'm' */
    {0x00,0x00,0x16,0x19,0x11,0x11,0x11}, /* 'n' */
    {0x00,0x00,0x0E,0x11,0x11,0x11,0x0E}, /* 'o' */
    {0x00,0x00,0x1E,0x11,0x1E,0x10,0x10}, /* 'p' */
    {0x00,0x00,0x0D,0x13,0x0F,0x01,0x01}, /* 'q' */
    {0x00,0x00,0x16,0x19,0x10,0x10,0x10}, /* 'r' */
    {0x00,0x00,0x0E,0x10,0x0E,0x01,0x1E}, /* 's' */
    {0x08,0x08,0x1C,0x08,0x08,0x09,0x06}, /* 't' */
    {0x00,0x00,0x11,0x11,0x11,0x13,0x0D}, /* 'u' */
    {0x00,0x00,0x11,0x11,0x11,0x0A,0x04}, /* 'v' */
    {0x00,0x00,0x11,0x11,0x15,0x15,0x0A}, /* 'w' */
    {0x00,0x00,0x11,0x0A,0x04,0x0A,0x11}, /* 'x' */
    {0x00,0x00,0x11,0x11,0x0F,0x01,0x0E}, /* 'y' */
    {0x00,0x00,0x1F,0x02,0x04,0x08,0x1F}, /* 'z' */
    {0x02,0x04,0x04,0x08,0x04,0x04,0x02}, /* '{' */
    {0x04,0x04,0x04,0x04,0x04,0x04,0x04}, /* '|' */
    {0x08,0x04,0x04,0x02,0x04,0x04,0x08}, /* '}' */
    {0x00,0x04,0x02,0x1F,0x02,0x04,0x00}, /* '~' */
};

/* The choice of rasterizer is shared by drawing and ink measurement.
 * The latter also works before gfx_open. */
static void *gfx_text_font(double scale) {
    int size;
    if (!FLOAT_TO_INT_EXACT_RANGE(scale, int, 1, (INT_MAX - 2) / 6, &size) ||
        !ttf_available() || !ttf_render_supported())
        return NULL;
    return ttf_font_for_scale(size);
}

static const unsigned char *bitmap_glyph(unsigned char ch) {
    if (ch < 32 || ch > 126) ch = '?';
    return font5x7[ch - 32];
}

static long double bitmap_cell_start(long double pen, int cell, double scale) {
    return pen + (long double)cell * scale;
}

static long double bitmap_next_pen(long double pen, double scale) {
    return bitmap_cell_start(pen, 6, scale);
}

/* The scale slot also accepts a handle. Only the default font requires
 * live filesystem discovery, so only that path refuses replay. */
static Value *text_handle(Value *arg, int slot) {
    if (!arg || arg->type != VAL_LIST || arg->data.list.count <= slot) return NULL;
    Value *v = list_get_ref(arg, slot);
    return is_font_handle(v) ? v : NULL;
}

static void *explicit_font(Value *handle, const char *who) {
    GfxFont *entry = *font_link(handle);
    if (!entry) rt_error(EK_VALUE, 0, "%s: closed or unknown font handle", who);
    return entry ? entry->font : NULL;
}

/* gfx_text of [x, y, text, r, g, b] or [x, y, text, r, g, b, scale_or_font] */
Value* builtin_gfx_text(Value *arg) {
    STRICT_LIST_MAX(arg, 7, "gfx_text");
    if (reject_nul_args(arg, 0, 8, "gfx_text")) return make_null();
    Value *handle = text_handle(arg, 6);
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count < 6
              || !gfx_nums(arg, 0, 2)
              || list_elem_type(arg, 2) != VAL_STR
              || !gfx_nums(arg, 3, handle ? 6 : 7),
              "gfx_text",
              "[number x, number y, string text, number r, number g, number b] and an optional number scale",
              make_null());
    double x = eigs_list_float(arg, 0, __func__);
    if (g_has_error) return make_null();
    double y = eigs_list_float(arg, 1, __func__);
    if (g_has_error) return make_null();
    double scale = !handle && arg->data.list.count >= 7 ? eigs_list_float(arg, 6, __func__) : 1;
    if (g_has_error) return make_null();
    if (scale < 1) scale = 1;
    int colour[4];
    if (!gfx_colour(arg, 3, 0, colour, __func__)) return make_null();
    const char *text = list_get_ref(arg, 2)->data.str;
    if (__builtin_expect(g_replay_enabled && !handle, 0)) {
        rt_error(EK_IO, 0, "gfx_text: not replayable under EIGS_REPLAY (file-read boundary; see docs/reference/TRACE.md)");
        return make_null();
    }
    GFX_LOCK();
    void *font = handle ? explicit_font(handle, "gfx_text") : NULL;
    if (g_has_error) return make_null();
    if (!g_renderer || !*text) return make_null(); /* nothing to draw. */
    EigsRect area = gfx_drawable();
    if (!handle) font = gfx_text_font(scale);
    if (font) {
        SDL_Color col = {EIGS_NARROW(Uint8, colour[0]), EIGS_NARROW(Uint8, colour[1]), EIGS_NARROW(Uint8, colour[2]), 255};
        void *surf = p_TTF_RenderUTF8_Blended(font, text, col);
        if (surf) {
            SDL_Texture *tex = p_SDL_CreateTextureFromSurface(g_renderer, surf);
            p_SDL_FreeSurface(surf);
            if (tex) {
                int tw = 0, th = 0;
                if (p_SDL_QueryTexture(tex, NULL, NULL, &tw, &th) == 0 && tw > 0 && th > 0) {
                    /* Clip the destination and source from the same integer
                     * texture origin. Rounding a negative half-pixel again
                     * after adding its size stretches the last source texel. */
                    long double tx = roundl(x), ty = roundl(y);
                    EigsShape shape;
                    if (!gfx_rect_ld(tx, ty, tw, th, &area, &shape, __func__)) {
                        p_SDL_DestroyTexture(tex); return make_null();
                    }
                    if (!shape.empty && gfx_texture_blend(tex, "gfx_text")) {
                        SDL_Rect dst = {shape.x, shape.y, shape.w, shape.h};
                        SDL_Rect src = {0, 0, shape.w, shape.h};
                        /* These computed offsets are integral and C-int sized;
                         * their narrowing from long double to double is exact. */
                        (void)FLOAT_TO_INT_ROUND_CLAMP_BETWEEN((long double)shape.x-tx, int, 0, tw, &src.x);
                        (void)FLOAT_TO_INT_ROUND_CLAMP_BETWEEN((long double)shape.y-ty, int, 0, th, &src.y);
                        if (p_SDL_RenderCopy(g_renderer, tex, &src, &dst) < 0 && handle)
                            rt_error(EK_IO, 0, "gfx_text: %s", p_SDL_GetError());
                    }
                    p_SDL_DestroyTexture(tex);
                    return make_null(); /* TTF rendering completed, including an empty intersection. */
                }
                p_SDL_DestroyTexture(tex);
            }
        } else {
            /* SDL_ttf cannot create a zero-width surface. If measurement
             * succeeded with width zero, this draw is already complete. */
            int w, h;
            if (p_TTF_SizeUTF8(font, text, &w, &h) == 0 && w == 0)
                return make_null(); /* zero-width TTF text. */
        }
    }
    if (handle) {
        rt_error(EK_IO, 0, "gfx_text: cannot render font: %s", p_SDL_GetError());
        return make_null();
    }
    gfx_draw_colour(colour, 255);
    long double cx = x;
    for (const char *p = text; *p; ++p) {
        const unsigned char *glyph = bitmap_glyph(eigs_char_byte(*p));
        for (int row = 0; row < 7; ++row)
            for (int col = 0; col < 5; ++col)
                if (glyph[row] & (0x10 >> col)) {
                    EigsShape cell;
                    if (!gfx_rect_ld(bitmap_cell_start(cx, col, scale), bitmap_cell_start(y, row, scale),
                                     scale, scale, &area, &cell, __func__)) return make_null();
                    gfx_fill_shape(&cell);
                }
        cx = bitmap_next_pen(cx, scale);
        if (cx >= (long double)area.x + area.w) break;
    }
    return make_null(); /* graphics commands return null. */
}

/* gfx_text_width of [text, scale_or_font?] (or of "text") — pixel width of `text`
 * under the ACTIVE text renderer: TTF metrics when SDL2_ttf + a font are
 * loaded, the bitmap advance (len * 6 * scale) otherwise. lib/ui layout
 * routes through this so proportional text doesn't break centering (#593).
 * Works without an open window (layout can be computed before gfx_open). */
Value* builtin_gfx_text_width(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "gfx_text_width");
    if (reject_nul_args(arg, 0, 8, "gfx_text_width")) return make_null();
    const char *text = NULL;
    int scale = 1;
    Value *handle = text_handle(arg, 1);
    int bad_scale = 0;
    if (arg && arg->type == VAL_STR) {
        text = arg->data.str;
    } else if (arg && arg->type == VAL_LIST && arg->data.list.count >= 1
               && list_elem_type(arg, 0) == VAL_STR) {
        text = list_get_ref(arg, 0)->data.str;
        if (!handle && arg->data.list.count >= 2) {
            if ((list_elem_type(arg, 1) == VAL_FLOAT || list_elem_type(arg, 1) == VAL_INT)) {
                int64_t rounded;
                if (!eigs_list_magnitude(arg, 1, INT_MIN, INT_MAX, &rounded,
                                         "gfx_text_width")) return make_null();
                scale = EIGS_NARROW(int, rounded);
            } else
                bad_scale = 1;
        }
    }
    /* #1007: converted out of its #971 deferral marker. Since #2502 it raises
     * type_mismatch in every EIGS_STRICT state; tests/test_gfx_text.eigs
     * pins `gfx_text_width of 5` to that raise. */
    ARG_GUARD(!text, "gfx_text_width",
              "string text or [string text, number scale]", make_int(0));
    /* A wrong-typed SCALE is the COERCION shape, not a stand-in one: the
     * width for scale 1 used to be computed and returned. STRICT_REQUIRE
     * refuses it with type_mismatch in every EIGS_STRICT state (#2502). */
    STRICT_REQUIRE(bad_scale, "gfx_text_width", "[string text, number scale]");
    if (__builtin_expect(g_replay_enabled && !handle, 0)) {
        rt_error(EK_IO, 0, "gfx_text_width: not replayable under EIGS_REPLAY "
                 "(font file-read boundary; see docs/reference/TRACE.md)");
        return make_int(0);
    }
    if (scale < 1) scale = 1;
    GFX_LOCK();
    void *font = handle ? explicit_font(handle, "gfx_text_width") : NULL;
    if (g_has_error) return make_null();
    if (!*text) return make_int(0);
    if (!handle && ttf_available()) font = ttf_font_for_scale(scale);
    int w, h;
    if (font && p_TTF_SizeUTF8(font, text, &w, &h) == 0) return make_int(w);
    if (handle) {
        rt_error(EK_IO, 0, "gfx_text_width: %s", p_SDL_GetError());
        return make_null();
    }
    size_t length = strlen(text);
    if (length > EIGS_NARROW(uint64_t, INT64_MAX) / 6 / EIGS_NARROW(uint64_t, scale)) {
        rt_error(EK_VALUE, 0, "gfx_text_width: pixel width does not fit an int64");
        return make_null();
    }
    return make_int(EIGS_NARROW(int64_t, length) * 6 * scale);
}

typedef struct { int64_t left, top, right, bottom; } TextInk;

static void ink_add_pixel(TextInk *ink, int64_t x, int64_t y) {
    if (ink->right == 0 || x < ink->left) ink->left = x;
    if (ink->bottom == 0 || y < ink->top) ink->top = y;
    if (x >= ink->right) ink->right = x + 1;
    if (y >= ink->bottom) ink->bottom = y + 1;
}

/* TTF_RenderUTF8_Blended returns a software surface of 32-bit ARGB pixels.
 * Reading the final alpha mask accounts for kerning, shaping, glyph bearings
 * and antialiasing as drawn. The SDL2 public surface prefix is stable. */
static int ttf_text_ink(void *font, const char *text, TextInk *ink) {
    SDL_Color white = {255, 255, 255, 255};
    void *surface = p_TTF_RenderUTF8_Blended(font, text, white);
    if (!surface) {
        int w, h;
        return p_TTF_SizeUTF8(font, text, &w, &h) == 0 && w == 0;
    }
    struct {
        Uint32 flags;
        void *format;
        int w, h, pitch;
        void *pixels;
    } raster;
    memcpy(&raster, surface, sizeof raster);
    for (int y = 0; y < raster.h; y++) {
        const Uint32 *row = (const Uint32 *)((const Uint8 *)raster.pixels +
                                             EIGS_NARROW(size_t, y) * raster.pitch);
        for (int x = 0; x < raster.w; x++)
            if (row[x] >> 24) ink_add_pixel(ink, x, y);
    }
    p_SDL_FreeSurface(surface);
    return 1;
}

/* The final edge is the last cell's rounded origin plus its length, with
 * rounding to a pixel only after addition (eigs_geom_shape). When a cell
 * straddles screen zero, gfx_edges_ld clips its near edge before narrowing. */
static int bitmap_ink_span(long double first, long double last_cell, double scale,
                           int64_t *near_edge, int64_t *far_edge) {
    long double end = last_cell + scale;
    GfxSpan span = gfx_span(last_cell < 0 && end > 0 ? 0 : last_cell, end);
    return FLOAT_TO_INT_EXACT(round((double)first), int64_t, near_edge) &&
           FLOAT_TO_INT_EXACT(round(span.start + span.length), int64_t, far_edge);
}

static int bitmap_text_ink(const char *text, double scale, double x, double y, TextInk *ink) {
    if (strlen(text) > EIGS_NARROW(uint64_t, INT64_MAX) / 6) return 0;
    int64_t pen = 0;
    long double screen_pen = x, first_pen = x, last_pen = x;
    for (const char *p = text; *p; ++p, pen += 6) {
        const unsigned char *glyph = bitmap_glyph(eigs_char_byte(*p));
        int64_t old_right = ink->right;
        for (int row = 0; row < 7; row++)
            for (int col = 0; col < 5; col++)
                if (glyph[row] & (0x10 >> col))
                    ink_add_pixel(ink, pen + col, row);
        if (ink->right != old_right) {
            if (!old_right) first_pen = screen_pen;
            last_pen = screen_pen;
        }
        screen_pen = bitmap_next_pen(screen_pen, scale);
    }
    if (!ink->right) return 1;
    int64_t integer_scale;
    if (x == 0 && y == 0 && FLOAT_TO_INT_EXACT(scale, int64_t, &integer_scale)) {
        /* Exact integer bounds remain useful outside renderer coordinate range. */
        int64_t *edges[] = {&ink->left, &ink->top, &ink->right, &ink->bottom};
        for (int i = 0; i < 4; i++)
            if (__builtin_mul_overflow(*edges[i], integer_scale, edges[i])) return 0;
        return 1;
    }
    return bitmap_ink_span(bitmap_cell_start(first_pen, ink->left % 6, scale),
                           bitmap_cell_start(last_pen, (ink->right - 1) % 6, scale),
                           scale, &ink->left, &ink->right) &&
           bitmap_ink_span(bitmap_cell_start(y, EIGS_NARROW(int, ink->top), scale),
                           bitmap_cell_start(y, EIGS_NARROW(int, ink->bottom - 1), scale),
                           scale, &ink->top, &ink->bottom);
}

static int position_ttf_ink(TextInk *ink, double x, double y) {
    if (!ink->right) return 1;
    int64_t px, py;
    return FLOAT_TO_INT_EXACT(round(x), int64_t, &px) &&
           FLOAT_TO_INT_EXACT(round(y), int64_t, &py) &&
           !__builtin_add_overflow(ink->left, px, &ink->left) &&
           !__builtin_add_overflow(ink->right, px, &ink->right) &&
           !__builtin_add_overflow(ink->top, py, &ink->top) &&
           !__builtin_add_overflow(ink->bottom, py, &ink->bottom);
}

/* gfx_text_ink of [text, scale_or_font, x, y], [text, scale_or_font?] or a string — pixel ink bounds
 * [left, top, right, bottom] at the given origin (default 0, 0), exclusive
 * on the right and bottom. A string with no ink has four zero edges. */
Value* builtin_gfx_text_ink(Value *arg) {
    STRICT_LIST_MAX(arg, 4, "gfx_text_ink");
    if (reject_nul_args(arg, 0, 8, "gfx_text_ink")) return make_null();
    int n = arg && arg->type == VAL_LIST ? arg->data.list.count : 0;
    Value *handle = text_handle(arg, 1);
    int packed = n >= 1 && n != 3 && list_elem_type(arg, 0) == VAL_STR &&
                 gfx_nums(arg, handle ? 2 : 1, n);
    ARG_GUARD(!packed && !(arg && arg->type == VAL_STR), "gfx_text_ink",
              "string text, [string text, number scale] or [string text, number scale, number x, number y]", make_null());
    const char *text = packed ? list_get_ref(arg, 0)->data.str : arg->data.str;
    double scale = !handle && n >= 2 ? eigs_list_float(arg, 1, __func__) : 1;
    if (g_has_error) return make_null();
    double x = n == 4 ? eigs_list_float(arg, 2, __func__) : 0;
    if (g_has_error) return make_null();
    double y = n == 4 ? eigs_list_float(arg, 3, __func__) : 0;
    if (g_has_error) return make_null();
    if (scale < 1) scale = 1;
    if (__builtin_expect(g_replay_enabled && !handle, 0)) {
        rt_error(EK_IO, 0, "gfx_text_ink: not replayable under EIGS_REPLAY "
                 "(font file-read boundary; see docs/reference/TRACE.md)");
        return make_null();
    }
    TextInk ink = {0};
    GFX_LOCK();
    void *font = handle ? explicit_font(handle, "gfx_text_ink") : NULL;
    if (g_has_error) return make_null();
    if (!handle && *text) font = gfx_text_font(scale);
    int measured = font && (!*text || ttf_text_ink(font, text, &ink));
    if (handle && !measured) {
        rt_error(EK_IO, 0, "gfx_text_ink: %s", p_SDL_GetError());
        return make_null();
    }
    int fits = measured
             ? position_ttf_ink(&ink, x, y)
             : bitmap_text_ink(text, scale, x, y, &ink);
    if (!fits) {
        rt_error(EK_VALUE, 0, "gfx_text_ink: pixel extent does not fit an int64");
        return make_null();
    }
    Value *out = make_list(4);
    list_append_owned(out, make_int(ink.left));
    list_append_owned(out, make_int(ink.top));
    list_append_owned(out, make_int(ink.right));
    list_append_owned(out, make_int(ink.bottom));
    return out;
}

/* gfx_text_height of scale_or_font? (number, font, [scale_or_font], or null → 1) — pixel line
 * height under the ACTIVE text renderer: TTF font height when active,
 * the bitmap glyph height (7 * scale) otherwise. */
Value* builtin_gfx_text_height(Value *arg) {
    STRICT_LIST_MAX(arg, 1, "gfx_text_height");
    if (reject_nul_args(arg, 0, 1, "gfx_text_height")) return make_null();
    Value *handle = is_font_handle(arg) ? arg : text_handle(arg, 0);
    GFX_LOCK();
    if (handle) {
        void *font = explicit_font(handle, "gfx_text_height");
        if (!font) return make_null();
        return make_int(p_TTF_FontHeight(font));
    }
    int scale = 1;
    /* #1007, the COERCION shape: a wrong-typed scale silently fell back to
     * 1 and the caller was told the height it did not ask for. There is no
     * stand-in to name (the height for scale 1 used to be returned), so this
     * is a STRICT_REQUIRE, which raises type_mismatch in every EIGS_STRICT
     * state (#2502). */
    STRICT_REQUIRE(arg && arg->type != VAL_NULL && !val_is_number(arg)
                   && !(arg->type == VAL_LIST && arg->data.list.count >= 1
                        && (list_elem_type(arg, 0) == VAL_FLOAT || list_elem_type(arg, 0) == VAL_INT)),
                   "gfx_text_height", "number scale, [number scale] or null");
    if (arg && val_is_number(arg)) {
        int64_t rounded;
        if (!eigs_magnitude_arg(arg, INT_MIN, INT_MAX, &rounded, "gfx_text_height"))
            return make_null();
        scale = EIGS_NARROW(int, rounded);
    } else if (arg && arg->type == VAL_LIST && arg->data.list.count >= 1
               && (list_elem_type(arg, 0) == VAL_FLOAT || list_elem_type(arg, 0) == VAL_INT)) {
        int64_t rounded;
        if (!eigs_list_magnitude(arg, 0, INT_MIN, INT_MAX, &rounded, "gfx_text_height"))
            return make_null();
        scale = EIGS_NARROW(int, rounded);
    }
    if (__builtin_expect(g_replay_enabled, 0)) {
        rt_error(EK_IO, 0, "gfx_text_height: not replayable under EIGS_REPLAY "
                 "(font file-read boundary; see docs/reference/TRACE.md)");
        return make_int(0);
    }
    if (scale < 1) scale = 1;
    if (ttf_available()) {
        void *font = ttf_font_for_scale(scale);
        if (font) return make_int(p_TTF_FontHeight(font));
    }
    return make_int(INT64_C(7) * scale);
}

/* ---- Audio Builtins ---- */

/* ================================================================
 * AUDIO CHANNEL MIXER (Tidepool GAP-002 / GAP-003)
 * ================================================================
 * The device runs in callback mode; up to AUDIO_MAX_CHANNELS clips play
 * concurrently, each with its own live volume and loop count (-1 =
 * infinite — the callback rewinds, so looping no longer multiplies
 * memory the way queue-mode audio_play_loop's N queued copies did).
 * Channel state is mutated only under SDL_LockAudioDevice. The pool
 * always succeeds: when full, the oldest finite channel is recycled
 * (callers historically ignore audio_play's return value, so a refusal
 * would be silent — see the fixed-pool rule). */
#define AUDIO_MAX_CHANNELS 16
typedef struct {
    int16_t *samples;   /* owned; freed on recycle/clear/close */
    int      count;
    int      pos;
    int      loops;     /* -1 infinite, else passes remaining */
    double   volume;    /* 0.0 .. 4.0 */
    int      active;
    unsigned seq;       /* recycle-oldest ordering */
} AudioChannel;
static AudioChannel g_audio_ch[AUDIO_MAX_CHANNELS];
static unsigned g_audio_seq = 0;

static void audio_mix_callback(void *ud, uint8_t *stream, int len) {
    (void)ud;
    int16_t *out = (int16_t*)stream;
    int n = len / 2;
    memset(stream, 0, EIGS_NARROW(size_t, len));
    for (int c = 0; c < AUDIO_MAX_CHANNELS; c++) {
        AudioChannel *ch = &g_audio_ch[c];
        if (!ch->active || !ch->samples || ch->count <= 0) continue;
        const double vol = ch->volume;
        /* Keep the integer mix for exact gains, including the default 1.0. */
        int32_t whole = 0;
        const int integral = FLOAT_TO_INT_EXACT_RANGE(vol, int32_t, 0, 4, &whole);
        for (int i = 0; i < n; i++) {
            if (ch->pos >= ch->count) {
                if (ch->loops < 0) { ch->pos = 0; }
                else if (ch->loops > 1) { ch->loops--; ch->pos = 0; }
                else { ch->active = 0; break; }
            }
            /* At gain <= 4 both the contribution and the sum fit int32_t,
             * so opposite signs can cancel before clipping. */
            int32_t v = (int32_t)out[i];
            int32_t scaled = ch->samples[ch->pos++];
            if (integral) scaled *= whole;
            else (void)FLOAT_TO_INT_ROUND_CLAMP(scaled * vol, int32_t, &scaled);
            v += scaled;
            if (v > 32767) v = 32767;
            if (v < -32768) v = -32768;
            out[i] = EIGS_NARROW(int16_t, v);
        }
    }
}

static int audio_sample_type_ok(ValType type, int i) {
    if (type == VAL_FLOAT || type == VAL_INT) return 1;
    rt_error(EK_TYPE, 0, "audio samples: element %d is %s, expected a number\n",
             i, val_type_name(type));
    return 0;
}

/* #2447: even when the clip will not play, validate the list's element
 * types. Buffers are numeric by construction. No PCM allocation or sample
 * conversion is needed here. Live playback checks types during conversion. */
static void audio_check_discarded_samples(Value *samples) {
    if (!samples || samples->type != VAL_LIST) return;
    for (int i = 0; i < samples->data.list.count; i++) {
        if (!audio_sample_type_ok(list_elem_type(samples, i), i)) return;
    }
}

/* Convert samples (floats -1..1) to an owned int16 buffer. Accepts a
 * VAL_LIST or a VAL_BUFFER (#578 — the buffer is the type the language
 * recommends for bulk samples and what a DAW render produces; forcing a
 * buffer→list conversion per play meant millions of appends + VAL_FLOAT
 * allocations just to feed the mixer). Returns NULL on bad shape or an
 * over-64MB clip. */
static int16_t* audio_convert_samples(Value *samples, int *out_n) {
    if (!samples) return NULL;
    int n=samples->type==VAL_BUFFER ? samples->data.buffer.count :
          samples->type==VAL_LIST ? samples->data.list.count : 0;
    if (n<=0) return NULL;
    if (EIGS_NARROW(size_t, n)>64u*1024u*1024u/sizeof(int16_t)) {
        audio_check_discarded_samples(samples);
        return NULL;
    }
    int16_t *buf=xmalloc_array(n,sizeof *buf);
    for (int i=0;i<n;++i) {
        double s;
        if (samples->type==VAL_BUFFER) {
            /* R1.6d-D1: stored data crosses the final finite boundary once. */
            s=buffer_conversion_f64(samples,i);
        } else {
            EigsSlot sample=list_slot(samples,i);
            if (!audio_sample_type_ok(slot_type(sample), i)) {
                free(buf);return NULL;
            }
            s=eigs_slot_float(sample,__func__);
        }
        if (g_has_error) { free(buf);return NULL; }
        /* Clamp before multiplying so even a finite 1e308 sample cannot
         * overflow its conversion. Q7/Q4 then round the PCM integer. */
        if (s>1) s=1;
        if (s< -1) s= -1;
        int pcm;
        if (!eigs_slot_bounded(slot_from_f64(s*32767),-32767,32767,&pcm,__func__)) { free(buf);return NULL; }
        buf[i]=EIGS_NARROW(int16_t, pcm);
    }
    *out_n=n;return buf;
}

/* Install a clip on a free (else oldest-finite, else oldest) channel.
 * Takes ownership of buf. Returns the 1-based channel id. */
static int audio_install_channel(int16_t *buf, int n, int loops) {
    int slot = -1;
    p_SDL_LockAudioDevice(g_audio_device);
    for (int c = 0; c < AUDIO_MAX_CHANNELS; c++)
        if (!g_audio_ch[c].active) { slot = c; break; }
    if (slot < 0) {
        unsigned best = 0; int best_c = -1;
        for (int c = 0; c < AUDIO_MAX_CHANNELS; c++) {
            AudioChannel *ch = &g_audio_ch[c];
            if (ch->loops >= 0 && (best_c < 0 || ch->seq < best)) {
                best = ch->seq; best_c = c;
            }
        }
        if (best_c < 0) {
            for (int c = 0; c < AUDIO_MAX_CHANNELS; c++)
                if (best_c < 0 || g_audio_ch[c].seq < best) {
                    best = g_audio_ch[c].seq; best_c = c;
                }
        }
        slot = best_c;
    }
    AudioChannel *ch = &g_audio_ch[slot];
    if (ch->samples) free(ch->samples);
    ch->samples = buf;
    ch->count = n;
    ch->pos = 0;
    ch->loops = loops;
    ch->volume = 1.0;
    ch->active = 1;
    ch->seq = ++g_audio_seq;
    p_SDL_UnlockAudioDevice(g_audio_device);
    return slot + 1;
}

static void audio_free_channels(int lock) {
    if (lock && g_audio_device) p_SDL_LockAudioDevice(g_audio_device);
    for (int c = 0; c < AUDIO_MAX_CHANNELS; c++) {
        if (g_audio_ch[c].samples) free(g_audio_ch[c].samples);
        memset(&g_audio_ch[c], 0, sizeof(AudioChannel));
    }
    if (lock && g_audio_device) p_SDL_UnlockAudioDevice(g_audio_device);
}

/* audio_open of [freq, channels] — open the mixer device (callback mode) */
Value* builtin_audio_open(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "audio_open");
    /* #1007: argument shape BEFORE the environment check. A type mistake is a
     * mistake whether or not libSDL2 is present, and checking it first is
     * also what makes the guard reachable on a machine with no SDL — CI has
     * none, so a guard placed after the load would never be exercised there.
     * It raises type_mismatch in every EIGS_STRICT state (#2502), with or
     * without libSDL2. */
    /* #1007, the SHORT/NON-LIST half of the same defect, found by a blind
     * review against this binary: the element guard below is NESTED inside
     * `count >= 2`, so an argument that never reaches two elements skips it
     * entirely, falls through to the 44100/1 defaults and answers a REAL
     * device id. `audio_open of [48000]` was indistinguishable from a
     * well-formed call -- the caller who asked for 48000 was told it got
     * it, silently, in BOTH modes. That is the same silent success the
     * element check closes, reached by arity instead of by type, and it is
     * the shape the generators (audio_sine et al) already reject.
     *
     * COERCION shape, so STRICT_REQUIRE: there is no single stand-in to
     * name. Since #2502 it raises type_mismatch in every EIGS_STRICT state,
     * so no setting opens the device at the defaults for it. `null` stays
     * the documented "use the defaults" form (BUILTINS.md spells
     * `audio_open of null` out), so only a PRESENT, non-null argument
     * that is not a >= 2-element list is refused. Above the element guard, and
     * so above the SDL load -- the [135] rule. */
    STRICT_REQUIRE(arg && arg->type != VAL_NULL
                   && !(arg->type == VAL_LIST && arg->data.list.count >= 2),
                   "audio_open", "[number freq, number channels] or null");
    if (arg && arg->type == VAL_LIST && arg->data.list.count >= 2) {
        /* The same unchecked `eigs_float_arg(&(), __func__)` type-pun as gfx_open. That it is an
         * oversight rather than a convention is settled 180 lines down:
         * audio_stream_open guards this identical pair with `(type == VAL_FLOAT || type == VAL_INT)`
         * before reading it. */
        ARG_GUARD((list_elem_type(arg, 0) != VAL_FLOAT && list_elem_type(arg, 0) != VAL_INT) ||
                  (list_elem_type(arg, 1) != VAL_FLOAT && list_elem_type(arg, 1) != VAL_INT),
                  "audio_open", "[number freq, number channels]", make_int(0));
    }
    /* R1.6e-D1: channels are exact counts in 1..255. Validate all
     * deterministic arguments before SDL, device changes or a tape record. */
    int64_t freq = 44100, channels = 1;
    if (arg && arg->type == VAL_LIST && arg->data.list.count >= 2) {
        if (!eigs_list_int_range(arg, 0, INT_MIN, INT_MAX, &freq, "audio_open")
            || !eigs_list_int_range(arg, 1, 1, 255, &channels, "audio_open"))
            return make_int(0);
        /* #1821: generator refusal must not depend on an untaped device
         * rate. N5 checked the rate exactly before this domain bound. */
        if (freq > AUDIO_MAX_DEVICE_RATE) {
            rt_error(EK_VALUE, 0,
                     "audio_open: rate exceeds %d Hz (30-second generator limit)",
                     AUDIO_MAX_DEVICE_RATE);
            return make_null();
        }
    }
    if (!g_sdl_lib) { if (!load_sdl2()) return make_int(0); }  /* 0 is not a device id -- libSDL2 unavailable is environment state, not an argument */
    if (!p_SDL_OpenAudioDevice) {
        fprintf(stderr, "audio_open: SDL2 audio symbols not available\n");
        return make_int(0);  /* SDL2 audio symbols missing -- same no-device-id 0, detail on stderr above */
    }
    p_SDL_Init(MY_SDL_INIT_AUDIO);

    SDL_AudioSpec want = {0}, have = {0};
    want.freq = 44100;
    want.format = MY_SDL_AUDIO_S16LSB;
    want.channels = 1;
    want.samples = 1024;
    want.callback = audio_mix_callback;

    want.freq = EIGS_NARROW(int, freq);
    want.channels = EIGS_NARROW(Uint8, channels);

    g_audio_device = p_SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
    if (g_audio_device < 2) { g_audio_device = 0; return make_int(0); }  /* SDL_OpenAudioDevice failed; valid ids are >= 2, so 0 is the no-device result and g_audio_device is reset to match */
    g_audio_freq = have.freq;
    g_audio_channels = have.channels;
    p_SDL_PauseAudioDevice(g_audio_device, 0); /* start playing */
    return make_int(g_audio_device);
}

/* audio_close of null */
Value* builtin_audio_close(Value *arg) {
    (void)arg;
    if (g_audio_device) {
        p_SDL_CloseAudioDevice(g_audio_device); /* joins the audio thread */
        g_audio_device = 0;
        audio_free_channels(0);
    }
    return make_null(); /* audio_close answers null on every path -- this is the return value, not a stand-in for a rejected argument */
}

/* audio_pause of flag — 1=pause, 0=unpause */
Value* builtin_audio_pause(Value *arg) {
    /* #1007, COERCION shape: a wrong-typed flag fell back to 1 (pause), so
     * `audio_pause of "off"` PAUSED the device and said nothing. Above the
     * device check, the [135] rule. */
    STRICT_REQUIRE(arg && arg->type != VAL_NULL && !val_is_number(arg),
                   "audio_pause", "number flag (1 = pause, 0 = unpause) or null");
    int64_t pause = 1;
    if (arg && val_is_number(arg)
        && !eigs_int_arg_range(arg, INT_MIN, INT_MAX, &pause, "audio_pause"))
        return make_null();
    if (!g_audio_device) return make_null();  /* no device open: audio_pause answers null on every path -- the return value, not a rejected-argument stand-in */
    p_SDL_PauseAudioDevice(g_audio_device, EIGS_NARROW(int, pause));
    return make_null(); /* audio_pause answers null on every path -- this is the return value, not a stand-in for a rejected argument */
}

/* ================================================================
 * AUDIO CAPTURE (#579 — DeslanStudio F-DS-17, live recording input)
 * ================================================================
 * Pull-model recording: SDL_OpenAudioDevice(iscapture=1) in queue mode
 * (callback == NULL) accumulates samples in SDL's internal queue;
 * audio_capture_read drains them with SDL_DequeueAudio. No callback
 * means no C->eigs re-entry and no new threading surface — the shape
 * matches the existing polling clients (gfx_poll loops,
 * DeslanStudio's transport_tick_recording).
 *
 * Tape-first: captured audio is the textbook nondeterministic input,
 * so audio_capture_open and audio_capture_read are TAKE/RECORD
 * builtins. Under EIGS_REPLAY the TAKE short-circuits before any SDL
 * call — replay never opens or reads a real microphone; the recorded
 * device id and sample buffers are served off the tape. The b[…]
 * buffer encoding round-trips through N records natively.
 *
 * AUDIO_CAPTURE_READ_MAX bounds one device read at 2048 samples. Its encoded
 * value fits one tape record; larger values are also supported by the tape's
 * generic continuation framing. Callers drain by looping until the read comes back
 * empty; the loop replays faithfully (one N record per call). */
#define AUDIO_CAPTURE_READ_MAX 2048

/* Build a VAL_BUFFER of `n` float samples in [-1, 1] from int16 PCM.
 * 32767 → 1.0 exactly (mirror of audio_convert_samples' s*32767). */
static Value* capture_samples_to_buffer(const int16_t *pcm, int n) {
    Value *v = xcalloc(1, sizeof(Value));
    v->type = VAL_BUFFER;
    v->data.buffer.owner = value_owner();
    v->refcount = 1;
    v->data.buffer.count = n;
    v->data.buffer.data = xcalloc(n > 0 ? EIGS_NARROW(size_t, n) : 1, sizeof(double));
    for (int i = 0; i < n; i++) {
        double s = (double)pcm[i] / 32767.0;
        if (s < -1.0) s = -1.0;   /* only -32768 exceeds */
        v->data.buffer.data[i] = s;
    }
    return v;
}

/* audio_capture_open of [freq, channels] — open the recording device
 * (queue mode, iscapture=1). Defaults 44100/1 like audio_open;
 * allowed_changes=0 so SDL converts to exactly the requested format.
 * Returns the device id (>= 2), or 0 when SDL/capture is unavailable.
 * Re-opening closes the previous capture device first. */
Value* builtin_audio_capture_open(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "audio_capture_open");
    /* #1007 names gfx_open and audio_open. This third site had the identical
     * unchecked pair and was found by grepping for the shape rather than
     * working the issue's list — of the three audio *_open builtins, none
     * guarded it (audio_stream_open only skipped the override).
     *
     * ABOVE the replay seam, deliberately. An argument's TYPE is
     * deterministic, so a rejected call is not a nondeterministic input and
     * must not touch the tape. Placed below TRACE_NONDET_TAKE it broke the
     * "exactly one record per call either way" contract in trace.h: the
     * capture run returned before TRACE_NONDET_RECORD and wrote NO record,
     * while the replay run's TAKE ran first and CONSUMED one — the next
     * audio_capture_open's — so every later record for this name shifted by
     * one and the rejected call replayed as a real device id. Executed:
     * capture printed `0 2 null` with 1 record on the tape, replay of that
     * same tape printed `2 2 null`, silently, even under EIGS_STRICT=1. */
    /* #1007, the SHORT/NON-LIST half of the same defect, found by a blind
     * review against this binary: the element guard below is NESTED inside
     * `count >= 2`, so an argument that never reaches two elements skips it
     * entirely, falls through to the 44100/1 defaults and answers a REAL
     * device id. `audio_capture_open of [48000]` was indistinguishable from a
     * well-formed call -- the caller who asked for 48000 was told it got
     * it, silently, in BOTH modes. That is the same silent success the
     * element check closes, reached by arity instead of by type, and it is
     * the shape the generators (audio_sine et al) already reject.
     *
     * COERCION shape, so STRICT_REQUIRE: there is no single stand-in to
     * name. Since #2502 it raises type_mismatch in every EIGS_STRICT state,
     * so no setting opens the device at the defaults for it. `null` stays
     * the documented "use the defaults" form (tests/test_audio.eigs
     * calls `audio_capture_open of null`), so only a PRESENT,
     * non-null argument that is not a >= 2-element list is refused. Above the element guard, and
     * so above the SDL load and above the tape seam (a rejected argument
     * is deterministic: it must neither consume nor write a record) --
     * the [135] rule. */
    STRICT_REQUIRE(arg && arg->type != VAL_NULL
                   && !(arg->type == VAL_LIST && arg->data.list.count >= 2),
                   "audio_capture_open", "[number freq, number channels] or null");
    if (arg && arg->type == VAL_LIST && arg->data.list.count >= 2) {
        ARG_GUARD((list_elem_type(arg, 0) != VAL_FLOAT && list_elem_type(arg, 0) != VAL_INT) ||
                  (list_elem_type(arg, 1) != VAL_FLOAT && list_elem_type(arg, 1) != VAL_INT),
                  "audio_capture_open", "[number freq, number channels]", make_int(0));
    }
    /* R1.6e-D1: channels are exact counts in 1..255. Validate all
     * deterministic arguments before SDL, device changes or a tape record. */
    int64_t freq = 44100, channels = 1;
    if (arg && arg->type == VAL_LIST && arg->data.list.count >= 2) {
        if (!eigs_list_int_range(arg, 0, INT_MIN, INT_MAX, &freq, "audio_capture_open")
            || !eigs_list_int_range(arg, 1, 1, 255, &channels, "audio_capture_open"))
            return make_int(0);
    }
    TRACE_NONDET_TAKE("audio_capture_open");
    if (!g_sdl_lib) {
        if (!load_sdl2()) TRACE_NONDET_RECORD("audio_capture_open", make_int(0));
    }
    if (!p_SDL_OpenAudioDevice || !p_SDL_DequeueAudio) {
        fprintf(stderr, "audio_capture_open: SDL2 capture symbols not available\n");
        TRACE_NONDET_RECORD("audio_capture_open", make_int(0));
    }
    p_SDL_Init(MY_SDL_INIT_AUDIO);

    SDL_AudioSpec want = {0}, have = {0};
    want.freq = 44100;
    want.format = MY_SDL_AUDIO_S16LSB;
    want.channels = 1;
    want.samples = 1024;
    want.callback = NULL;   /* queue mode: drain via SDL_DequeueAudio */

    want.freq = EIGS_NARROW(int, freq);
    want.channels = EIGS_NARROW(Uint8, channels);

    if (g_capture_device) {
        p_SDL_CloseAudioDevice(g_capture_device);
        g_capture_device = 0;
    }
    g_capture_device = p_SDL_OpenAudioDevice(NULL, 1, &want, &have, 0);
    if (g_capture_device < 2) {
        g_capture_device = 0;
        TRACE_NONDET_RECORD("audio_capture_open", make_int(0));
    }
    p_SDL_PauseAudioDevice(g_capture_device, 0); /* start recording */
    TRACE_NONDET_RECORD("audio_capture_open", make_int(g_capture_device));
}

/* audio_capture_read of null — drain accumulated samples since the
 * last read as a buffer of floats in [-1, 1] (interleaved when the
 * device was opened with channels > 1). At most
 * AUDIO_CAPTURE_READ_MAX samples per call — loop until the returned
 * buffer is empty to drain fully. Empty buffer = nothing new yet;
 * null = no capture device open. */
Value* builtin_audio_capture_read(Value *arg) {
    REQUIRE_NO_ARG(arg, "audio_capture_read");
    TRACE_NONDET_TAKE("audio_capture_read");
    if (!g_capture_device)
        TRACE_NONDET_RECORD("audio_capture_read", make_null());
    int16_t pcm[AUDIO_CAPTURE_READ_MAX];
    Uint32 got = p_SDL_DequeueAudio(g_capture_device, pcm, sizeof pcm);
    TRACE_NONDET_RECORD("audio_capture_read",
                        capture_samples_to_buffer(pcm, EIGS_NARROW(int, got / 2)));
}

/* audio_capture_close of null — stop and close the recording device.
 * Undrained samples are dropped. Safe to call twice / with no device. */
Value* builtin_audio_capture_close(Value *arg) {
    REQUIRE_NO_ARG(arg, "audio_capture_close");
    if (g_capture_device) {
        p_SDL_CloseAudioDevice(g_capture_device);
        g_capture_device = 0;
    }
    return make_null(); /* audio_capture_close answers null on every path -- this is the return value, not a stand-in for a rejected argument */
}

/* ================================================================
 * LIVE AUDIO STREAM (push/queue playback — DeslanStudio musical
 * typing, F-DS-17 live-synthesis path)
 * ================================================================
 * A dedicated playback device opened in queue mode (callback == NULL),
 * fed block-by-block via SDL_QueueAudio. It coexists with the callback
 * mixer device (audio_open) and the SDL_mixer music device — the OS
 * mixes all three. This is what a synth needs that the fixed-buffer
 * mixer channels cannot give: audio generated on the fly as notes start
 * and stop, with no pre-rendered clip. Queue mode (not a callback) keeps
 * the same no-C->eigs-re-entry / no-new-thread shape as audio_capture.
 *
 * Push (audio_stream_push) is a pure output SINK — no value flows back
 * into the program, so it is NOT traced. audio_stream_queued reads a
 * LIVE, timing-dependent value (samples still buffered) that steers the
 * caller's refill control flow, so it IS a nondeterministic input and
 * carries the TAKE/RECORD tape pair, exactly like audio_capture_read:
 * under EIGS_REPLAY the recorded queue depth replays and the pump makes
 * the same push decisions, keeping the session byte-deterministic. */

/* audio_stream_open of [freq, channels] — open the live streaming
 * playback device (queue mode, iscapture=0). Defaults 44100/1 like
 * audio_open; allowed_changes=0 so SDL converts to exactly the request.
 * Returns the device id (>= 2), or 0 when SDL/audio is unavailable.
 * Re-opening closes the previous stream device first. */
Value* builtin_audio_stream_open(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "audio_stream_open");
    /* This site never type-punned — the checks further down are part of the
     * condition — but it reached the same silent success by a different
     * route: a wrong-typed pair simply SKIPPED the override, opened the
     * device at 44100/1 and answered a real id, so a caller that asked for
     * 48000 was told it got what it asked for.
     *
     * ABOVE the SDL load, like its three siblings. This one was placed below
     * it at first, and the difference is invisible on a machine that HAS
     * libSDL2: the guard is reached and raises. CI has none, so the function
     * returned at `load_sdl2()` and the strict row read
     * "expected type_mismatch, got none" there and only there. A guard behind
     * an environment check is a guard that does not exist in the environment
     * that lacks it. */
    /* #1007, the SHORT/NON-LIST half of the same defect, found by a blind
     * review against this binary: the element guard below is NESTED inside
     * `count >= 2`, so an argument that never reaches two elements skips it
     * entirely, falls through to the 44100/1 defaults and answers a REAL
     * device id. `audio_stream_open of [48000]` was indistinguishable from a
     * well-formed call -- the caller who asked for 48000 was told it got
     * it, silently, in BOTH modes. That is the same silent success the
     * element check closes, reached by arity instead of by type, and it is
     * the shape the generators (audio_sine et al) already reject.
     *
     * COERCION shape, so STRICT_REQUIRE: there is no single stand-in to
     * name. Since #2502 it raises type_mismatch in every EIGS_STRICT state,
     * so no setting opens the device at the defaults for it. `null` stays
     * the documented "use the defaults" form (tests/test_audio.eigs
     * calls `audio_stream_open of null`), so only a PRESENT,
     * non-null argument that is not a >= 2-element list is refused. Above the element guard, and
     * so above the SDL load -- the [135] rule. */
    STRICT_REQUIRE(arg && arg->type != VAL_NULL
                   && !(arg->type == VAL_LIST && arg->data.list.count >= 2),
                   "audio_stream_open", "[number freq, number channels] or null");
    if (arg && arg->type == VAL_LIST && arg->data.list.count >= 2) {
        ARG_GUARD((list_elem_type(arg, 0) != VAL_FLOAT && list_elem_type(arg, 0) != VAL_INT) ||
                  (list_elem_type(arg, 1) != VAL_FLOAT && list_elem_type(arg, 1) != VAL_INT),
                  "audio_stream_open", "[number freq, number channels]", make_int(0));
    }
    /* R1.6e-D1: channels are exact counts in 1..255. Validate all
     * deterministic arguments before SDL, device changes or a tape record. */
    int64_t freq = 44100, channels = 1;
    if (arg && arg->type == VAL_LIST && arg->data.list.count >= 2) {
        if (!eigs_list_int_range(arg, 0, INT_MIN, INT_MAX, &freq, "audio_stream_open")
            || !eigs_list_int_range(arg, 1, 1, 255, &channels, "audio_stream_open"))
            return make_int(0);
    }
    if (!g_sdl_lib) { if (!load_sdl2()) return make_int(0); }  /* BUILTINS.md audio_stream_open: "0 when SDL/audio is unavailable"; libSDL2 absent is environment state */
    if (!p_SDL_OpenAudioDevice || !p_SDL_QueueAudio) {
        fprintf(stderr, "audio_stream_open: SDL2 audio symbols not available\n");
        return make_int(0);  /* SDL2 queue-audio symbols missing -- the same documented 0-when-unavailable result */
    }
    p_SDL_Init(MY_SDL_INIT_AUDIO);

    SDL_AudioSpec want = {0}, have = {0};
    want.freq = 44100;
    want.format = MY_SDL_AUDIO_S16LSB;
    want.channels = 1;
    want.samples = 1024;
    want.callback = NULL;   /* queue mode: feed via SDL_QueueAudio */

    want.freq = EIGS_NARROW(int, freq);
    want.channels = EIGS_NARROW(Uint8, channels);

    if (g_stream_device) {
        p_SDL_CloseAudioDevice(g_stream_device);
        g_stream_device = 0;
    }
    g_stream_device = p_SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
    if (g_stream_device < 2) { g_stream_device = 0; return make_int(0); }  /* SDL_OpenAudioDevice failed; valid ids are >= 2, so 0 is the documented unavailable result and g_stream_device is reset */
    g_stream_freq = have.freq;
    g_stream_channels = have.channels;
    p_SDL_PauseAudioDevice(g_stream_device, 0);  /* start playing */
    return make_int(g_stream_device);
}

/* audio_stream_push of samples — queue a block of float samples [-1, 1]
 * (VAL_LIST or VAL_BUFFER) onto the live stream. Same size cap / clamp /
 * NaN handling as audio_play (audio_convert_samples rejects an empty or
 * >64 MiB block). SDL_QueueAudio copies the block, so the temp buffer is
 * freed immediately. Pure sink, not traced. Returns 1 on success, 0 on a
 * closed device, bad shape, or an SDL queue error. */
Value* builtin_audio_stream_push(Value *arg) {
    /* #1007 round 3: above the device check, for the reason audio_play's is. */
    STRICT_REQUIRE(gfx_bad_samples(arg), "audio_stream_push",
                   "a list or buffer of samples, or null");
    if (!g_stream_device) {
        audio_check_discarded_samples(arg);
        if (g_has_error) return make_null();  /* invalid sample */
        return make_bool(0);  /* BUILTINS.md audio_stream_push: closed device */
    }
    int n = 0;
    int16_t *buf = audio_convert_samples(arg, &n);
    if (!buf) {
        /* Split so each return carries ONE verdict (#1008's lesson): a type
         * mistake in the sample list has already raised inside
         * audio_convert_samples, while an empty or over-64MB clip has not and
         * is a documented "nothing to play". */
        /* post-raise placeholder for a wrong-typed sample list. */
        if (g_has_error) return make_bool(0);
        /* an empty or over-64MB clip plays nothing, so 0 (no
         * channel) is the result, not a laundered argument mistake. */
        return make_bool(0);
    }
    int rc = p_SDL_QueueAudio(g_stream_device, buf,
                              EIGS_NARROW(Uint32, (EIGS_NARROW(size_t, n) * sizeof(int16_t))));
    free(buf);
    return make_bool(rc == 0);
}

/* audio_stream_queued of null — samples still buffered (not yet played)
 * on the live stream. The refill pump pushes another block only while
 * this stays under its latency target, so the queue cannot grow
 * unbounded. LIVE nondeterministic input → TAKE/RECORD tape pair (mirror
 * of audio_capture_read): the recorded depth replays so the pump is
 * deterministic under EIGS_REPLAY. Returns 0 when no stream is open.
 * Samples, not bytes (int16: bytes / 2). */
Value* builtin_audio_stream_queued(Value *arg) {
    REQUIRE_NO_ARG(arg, "audio_stream_queued");
    TRACE_NONDET_TAKE("audio_stream_queued");
    if (!g_stream_device || !p_SDL_GetQueuedAudioSize)
        TRACE_NONDET_RECORD("audio_stream_queued", make_int(0));
    Uint32 bytes = p_SDL_GetQueuedAudioSize(g_stream_device);
    TRACE_NONDET_RECORD("audio_stream_queued",
                        make_int(EIGS_NARROW(int64_t, (bytes / sizeof(int16_t)))));
}

/* audio_stream_clear of null — drop any buffered audio on the live
 * stream (flush for a panic / all-notes-off). Safe with no device. */
Value* builtin_audio_stream_clear(Value *arg) {
    REQUIRE_NO_ARG(arg, "audio_stream_clear");
    if (g_stream_device && p_SDL_ClearQueuedAudio)
        p_SDL_ClearQueuedAudio(g_stream_device);
    return make_null(); /* audio_stream_clear answers null on every path -- this is the return value, not a stand-in for a rejected argument */
}

/* audio_stream_close of null — stop and close the live stream device.
 * Buffered audio is dropped. Safe to call twice / with no device. */
Value* builtin_audio_stream_close(Value *arg) {
    REQUIRE_NO_ARG(arg, "audio_stream_close");
    if (g_stream_device) {
        p_SDL_CloseAudioDevice(g_stream_device);
        g_stream_device = 0;
    }
    return make_null(); /* audio_stream_close answers null on every path -- this is the return value, not a stand-in for a rejected argument */
}

/* audio_music_play of [path, loops] — stream a music file (mp3/ogg/wav) via
 * SDL_mixer. loops: -1 = loop forever, 0 = play once, N = N+1 plays. Replaces
 * any current track. A missing/unreadable/directory path raises io before
 * SDL setup; a readable but undecodable file raises io after setup. Returns
 * false when SDL/mixer/device setup or playback itself fails. */
Value* builtin_audio_music_play(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "audio_music_play");
    if (reject_nul_args(arg, 0, 8, "audio_music_play")) return make_null();
    /* #1007: both #971 deferral markers converted. Above load_sdl2(), the [135] rule. */
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count < 1
              || list_elem_type(arg, 0) != VAL_STR,
              "audio_music_play", "[string path, number loops]", make_bool(0));
    /* A wrong-typed `loops` is the COERCION shape: it fell back to -1
     * (forever), so a typo made the track loop rather than play once. */
    STRICT_REQUIRE(arg->data.list.count >= 2
                   && (list_elem_type(arg, 1) != VAL_FLOAT && list_elem_type(arg, 1) != VAL_INT),
                   "audio_music_play", "[string path, number loops]");
    int64_t loops = -1;
    if (arg->data.list.count >= 2
        && (list_elem_type(arg, 1) == VAL_FLOAT || list_elem_type(arg, 1) == VAL_INT)
        && !eigs_list_int_range(arg, 1, INT_MIN, INT_MAX, &loops, "audio_music_play"))
        return make_bool(0);
    if (__builtin_expect(g_replay_enabled, 0)) {
        rt_error(EK_IO, 0, "audio_music_play: not replayable under EIGS_REPLAY "
                 "(audio file-read boundary; see docs/reference/TRACE.md)");
        return make_bool(0);
    }
    const char *path = list_get_ref(arg, 0)->data.str;
    FILE *probe = fopen(path, "rb");
    if (!probe) {
        rt_error(EK_IO, 0, "audio_music_play: '%s': %s", path, strerror(errno));
        return make_null();
    }
    struct stat music_st;
    if (fstat(fileno(probe), &music_st) == 0 && S_ISDIR(music_st.st_mode)) {
        fclose(probe);
        rt_error(EK_IO, 0, "audio_music_play: '%s': %s", path, strerror(EISDIR));
        return make_null();
    }
    fclose(probe);
    if (!load_sdl2()) return make_bool(0);  /* the header's documented "0 on failure (missing mixer lib ...)" -- libSDL2 absent is environment state, not an argument */
    p_SDL_Init(MY_SDL_INIT_AUDIO);      /* ensure the audio subsystem is up */
    if (!load_sdl_mixer()) return make_bool(0);  /* SDL2_mixer not loadable -- the documented missing-mixer-lib 0 */
    if (!g_mixer_open) {
        p_Mix_Init(MY_MIX_INIT_MP3);
        /* Mix_OpenAudioDevice (not the legacy Mix_OpenAudio) so the music
         * device coexists with the SFX device opened via SDL_OpenAudioDevice. */
        if (p_Mix_OpenAudioDevice(44100, MY_AUDIO_S16SYS, 2, 2048, NULL, 0) < 0) {
            fprintf(stderr, "audio_music: Mix_OpenAudioDevice failed: %s\n",
                    p_SDL_GetError ? p_SDL_GetError() : "?");
            return make_bool(0);  /* Mix_OpenAudioDevice failed (no audio device) -- documented 0, detail on stderr above */
        }
        g_mixer_open = 1;
    }
    if (g_music) { p_Mix_HaltMusic(); p_Mix_FreeMusic(g_music); g_music = NULL; }
    g_music = p_Mix_LoadMUS(path);
    if (!g_music) {
        rt_error(EK_IO, 0, "audio_music_play: '%s': cannot decode: %s", path,
                 p_SDL_GetError ? p_SDL_GetError() : "?");
        return make_null();
    }
    if (p_Mix_PlayMusic(g_music, EIGS_NARROW(int, loops)) < 0) {
        fprintf(stderr, "audio_music: play failed: %s\n",
                p_SDL_GetError ? p_SDL_GetError() : "?");
        return make_bool(0);  /* Mix_PlayMusic failed -- documented 0; the function returns 1 only when the track is actually playing */
    }
    return make_bool(1);
}

/* audio_music_volume of v — music volume 0..128 */
Value* builtin_audio_music_volume(Value *arg) {
    STRICT_LIST_MAX(arg, 1, "audio_music_volume");
    /* #1007, COERCION shape: a wrong-typed volume fell through to v = 0 and
     * MUTED the music. Above the mixer-state check, the [135] rule. */
    STRICT_REQUIRE(!(arg && val_is_number(arg))
                   && !(arg && arg->type == VAL_LIST && arg->data.list.count >= 1
                        && (list_elem_type(arg, 0) == VAL_FLOAT || list_elem_type(arg, 0) == VAL_INT)),
                   "audio_music_volume", "number volume 0..128 or [number volume]");
    int v=0;
    if (arg && val_is_number(arg)) {
        if (!eigs_bounded_arg(arg,0,MY_MIX_MAX_VOLUME,&v,"audio_music_volume")) return make_null();
    } else if (arg && arg->type==VAL_LIST && arg->data.list.count>=1 &&
               (list_elem_type(arg,0)==VAL_FLOAT || list_elem_type(arg,0)==VAL_INT)) {
        if (!eigs_list_bounded(arg,0,0,MY_MIX_MAX_VOLUME,&v,"audio_music_volume")) return make_null();
    }
    if (!g_mixer_open || !p_Mix_VolumeMusic) return make_null(); /* no music mixer */
    p_Mix_VolumeMusic(v);
    return make_null(); /* audio_music_volume answers null on every path -- this is the return value, not a stand-in for a rejected argument */
}

/* audio_music_stop of null — halt and free the current track. */
Value* builtin_audio_music_stop(Value *arg) {
    (void)arg;
    if (g_mixer_open && p_Mix_HaltMusic) p_Mix_HaltMusic();
    if (g_music && p_Mix_FreeMusic) { p_Mix_FreeMusic(g_music); g_music = NULL; }
    return make_null(); /* audio_music_stop answers null on every path -- this is the return value, not a stand-in for a rejected argument */
}

/* audio_play of samples — convert float list [-1,1] to int16, queue */
Value* builtin_audio_play(Value *arg) {
    /* #1007 round 3: ABOVE the device check, the [135] rule applied to device
     * state rather than to the SDL load. Below it, `audio_play of 42` is
     * silent on any machine with no device open -- which is every CI runner
     * -- so the guard would exist only where nothing runs it. */
    STRICT_REQUIRE(gfx_bad_samples(arg), "audio_play",
                   "a list or buffer of samples, or null");
    if (!g_audio_device) {
        audio_check_discarded_samples(arg);
        if (g_has_error) return make_null();  /* invalid sample */
        return make_int(0);  /* BUILTINS.md audio_play: closed device */
    }
    int n = 0;
    int16_t *buf = audio_convert_samples(arg, &n);
    if (!buf) {
        /* post-raise placeholder for a wrong-typed sample list. */
        if (g_has_error) return make_int(0);
        /* an empty or over-64MB clip queues nothing. */
        return make_int(0);
    }
    return make_int(audio_install_channel(buf, n, 1));
}

/* audio_play_loop of [samples, loops] — play `samples` `loops` times on
 * one mixer channel. loops == -1 loops forever (the callback rewinds;
 * no memory multiplication — Tidepool GAP-002). Returns the channel id,
 * or 0 on a bad arg / closed device. */
Value* builtin_audio_play_loop(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "audio_play_loop");
    /* #1007: the mixed condition split, exactly as its #971 deferral marker asked. The
     * arg-shape half is loud; `!g_audio_device` is device state and stays
     * soft, and it moves BELOW the guard so the guard is reachable on a
     * machine with no audio device (the [135] rule). */
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count < 2
              || (list_elem_type(arg, 1) != VAL_FLOAT && list_elem_type(arg, 1) != VAL_INT),
              "audio_play_loop", "[samples, number loops]", make_int(0));
    int64_t exact_loops;
    if (!eigs_list_int_range(arg,1,INT_MIN,INT_MAX,&exact_loops,"audio_play_loop")) return make_int(0);
    int loops=EIGS_NARROW(int, exact_loops);
    ARG_GUARD(loops != -1 && (loops<1 || loops>10000),"audio_play_loop",
              "[samples, number loops] with loops == -1 or 1..10000",make_int(0));
    /* #1007 round 3: the samples slot, beside the loops slot and above the
     * device check for the same reachability reason. */
    /* #1637: a non-number sample element is refused here too, above the
     * device check: STRICT_REQUIRE raises type_mismatch in every EIGS_STRICT
     * state (#2502). */
    EIGS_VIEW(samples_view);
    Value *samples = list_get_view(arg, 0, &samples_view);
    STRICT_REQUIRE(gfx_bad_samples(samples)
                   || (list_elem_type(arg, 0) == VAL_LIST
                       && !gfx_list_all_num(samples)),
                   "audio_play_loop", "[list or buffer of samples, number loops]");
    if (!g_audio_device) return make_int(0);  /* BUILTINS.md audio_play_loop: "0 on ... closed device"; channel ids are slot+1 >= 1, so 0 is not a channel */
    int n = 0;
    int16_t *buf = audio_convert_samples(samples, &n);
    if (!buf) {
        /* post-raise placeholder for a wrong-typed sample list. */
        if (g_has_error) return make_int(0);
        /* an empty or over-64MB clip queues nothing. */
        return make_int(0);
    }
    return make_int(audio_install_channel(buf, n, loops));
}

/* audio_volume of [channel, vol] — live per-channel volume, 0.0..4.0
 * (Tidepool GAP-003). Returns 1, or 0 on a bad channel/arg. */
Value* builtin_audio_volume(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "audio_volume");
    /* #1007: the mixed condition split, as its #971 deferral marker asked. */
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count < 2
              || (list_elem_type(arg, 0) != VAL_FLOAT && list_elem_type(arg, 0) != VAL_INT)
              || (list_elem_type(arg, 1) != VAL_FLOAT && list_elem_type(arg, 1) != VAL_INT),
              "audio_volume", "[number channel, number volume]", make_int(0));
    int64_t channel;
    if (!eigs_list_int_range(arg,0,INT_MIN,INT_MAX,&channel,"audio_volume")) return make_int(0);
    double vol = eigs_list_float(arg, 1, "audio_volume");
    if (g_has_error) return make_int(0);
    if (vol < 0.0) vol = 0.0;
    if (vol > 4.0) vol = 4.0;
    if (!g_audio_device || channel<1 || channel>AUDIO_MAX_CHANNELS) return make_int(0); /* inactive channel */
    int c=EIGS_NARROW(int, channel)-1;
    p_SDL_LockAudioDevice(g_audio_device);
    int ok = g_audio_ch[c].active;
    if (ok) g_audio_ch[c].volume = vol;
    p_SDL_UnlockAudioDevice(g_audio_device);
    return make_int(ok);
}

/* audio_stop of channel — stop one mixer channel. Returns 1, or 0 on a
 * bad/inactive channel. */
Value* builtin_audio_stop(Value *arg) {
    /* #1007: the mixed condition split, as its #971 deferral marker asked. */
    ARG_GUARD(!arg || !val_is_number(arg), "audio_stop", "number channel",
              make_int(0));
    int64_t channel = 0;
    if (!eigs_int_arg_range(arg, INT_MIN, INT_MAX, &channel, "audio_stop"))
        return make_int(0);
    if (!g_audio_device) return make_int(0);  /* 0 means "the channel was not active", and with no device open none is */
    if (channel < 1 || channel > AUDIO_MAX_CHANNELS) return make_int(0);  /* 0 means "the channel was not active" -- an out-of-range id is inactive */
    int c = EIGS_NARROW(int, channel) - 1;
    p_SDL_LockAudioDevice(g_audio_device);
    int ok = g_audio_ch[c].active;
    g_audio_ch[c].active = 0;
    p_SDL_UnlockAudioDevice(g_audio_device);
    return make_int(ok);
}

/* audio_queue_size of null — bytes queued */
Value* builtin_audio_queue_size(Value *arg) {
    REQUIRE_NO_ARG(arg, "audio_queue_size");
    if (!g_audio_device) return make_int(0);  /* 0 bytes queued: with no device no channel holds unplayed samples */
    /* Mixer equivalent of the old queued-bytes count: unplayed bytes
     * summed over active FINITE channels (infinite loops would be
     * infinity; they are excluded so refill-style polls terminate). */
    int64_t bytes = 0;
    p_SDL_LockAudioDevice(g_audio_device);
    for (int c = 0; c < AUDIO_MAX_CHANNELS; c++) {
        AudioChannel *ch = &g_audio_ch[c];
        if (!ch->active || ch->loops < 0) continue;
        int64_t rem = (int64_t)(ch->count - ch->pos)
                    + ((int64_t)ch->loops - 1) * (int64_t)ch->count;
        bytes += rem * EIGS_NARROW(int64_t, sizeof(int16_t));
    }
    p_SDL_UnlockAudioDevice(g_audio_device);
    return make_int(bytes);
}

/* audio_clear of null — stop all mixer channels and free their clips */
Value* builtin_audio_clear(Value *arg) {
    (void)arg;
    if (g_audio_device) audio_free_channels(1);
    return make_null(); /* audio_clear answers null on every path -- this is the return value, not a stand-in for a rejected argument */
}

/* Validate the allocation size while it is still a double.  In particular,
 * never cast an out-of-range (or NaN) sample count to int: that conversion is
 * undefined in C. */
static int audio_generator_sample_count(double duration, int rate,
                                        const char *who, int *count) {
    double samples = duration * (double)rate;
    if (duration > AUDIO_GENERATOR_MAX_SECONDS) {
        rt_error(EK_VALUE, 0, "%s: duration exceeds the 30 second limit", who);
        return 0;
    }
    int64_t rounded;
    if (!eigs_slot_magnitude(slot_from_f64(samples), INT_MIN, INT_MAX, &rounded, who))
        return 0;
    /* Q7 magnitude (R2.6, the #1746 residue): the count is the ROUNDED
     * product (Q4, half away from zero) the reader just validated, never a
     * truncating cast of the double. */
    *count = rounded <= 0 ? 0 : EIGS_NARROW(int, rounded);
    return 1;
}

/* audio_sine of [freq, duration, amplitude] — generate sine wave samples */
Value* builtin_audio_sine(Value *arg) {
    STRICT_LIST_MAX(arg, 3, "audio_sine");
    /* #1007 round 2. The ARITY/SHAPE half of the same laundering: a short or
     * non-list argument was answered with an empty sample list, which is
     * indistinguishable from a legitimately empty generation (`n <= 0`
     * returns the same list four lines down). It now raises type_mismatch
     * in every EIGS_STRICT state (#2502). Found by a blind review measuring
     * the docs' "a wrong type, a short argument list or an out-of-domain
     * value raises" claim against the binary: eight sites answered 0
     * quietly. */
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count < 3,
              "audio_sine", "[number freq, number duration, number amplitude]", make_list(0));
    /* #1007, pointer-disclosure half. The generators BUILD their returned
     * samples out of these reads, so a type-pun here does not merely make a
     * wrong drawing call — it copies a reinterpreted `char *` into a list the
     * script can print. Executed on the parent binary,
     * `audio_sweep of ["100", 200, 0.01, 0.5, 0]` returned samples starting
     * 3.38e-314 / 3.32e-314 / 3.62e-314 on three consecutive runs: an ASLR
     * pointer value, disclosed into script-visible data and varying per run.
     * Seven builtins share the shape; the list was derived by running each
     * candidate twice and diffing (a per-run difference IS the disclosure),
     * not by reading names — audio_gain was missed by the reading. */
    ARG_GUARD((list_elem_type(arg, 0) != VAL_FLOAT && list_elem_type(arg, 0) != VAL_INT) ||
              (list_elem_type(arg, 1) != VAL_FLOAT && list_elem_type(arg, 1) != VAL_INT) ||
              (list_elem_type(arg, 2) != VAL_FLOAT && list_elem_type(arg, 2) != VAL_INT),
              "audio_sine", "[number freq, number duration, number amplitude]", make_list(0));
    double freq = eigs_list_float(arg, 0, __func__);
    double dur = eigs_list_float(arg, 1, __func__);
    double amp = eigs_list_float(arg, 2, __func__);
    if (g_has_error) return make_null();
    int rate = g_audio_freq > 0 ? g_audio_freq : 44100;
    int n;
    if (!audio_generator_sample_count(dur, rate, "audio_sine", &n)) return make_null();
    if (n <= 0) return make_list(0);

    Value *list = make_list(n);
    for (int i = 0; i < n; i++) {
        double t = (double)i / rate;
        double s = sin(2.0 * M_PI * freq * t) * amp;
        list_append_owned(list, make_float(eigs_math_result(s)));
    }
    return list;
}

/* audio_saw of [freq, duration, amplitude] — sawtooth wave */
Value* builtin_audio_saw(Value *arg) {
    STRICT_LIST_MAX(arg, 3, "audio_saw");
    /* #1007 round 2, the arity/shape half — see builtin_audio_sine. */
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count < 3,
              "audio_saw", "[number freq, number duration, number amplitude]", make_list(0));
    /* #1007, pointer-disclosure half. The generators BUILD their returned
     * samples out of these reads, so a type-pun here does not merely make a
     * wrong drawing call — it copies a reinterpreted `char *` into a list the
     * script can print. Executed on the parent binary,
     * `audio_sweep of ["100", 200, 0.01, 0.5, 0]` returned samples starting
     * 3.38e-314 / 3.32e-314 / 3.62e-314 on three consecutive runs: an ASLR
     * pointer value, disclosed into script-visible data and varying per run.
     * All six generators share the shape; guarding one would have left the
     * class open. */
    ARG_GUARD((list_elem_type(arg, 0) != VAL_FLOAT && list_elem_type(arg, 0) != VAL_INT) ||
              (list_elem_type(arg, 1) != VAL_FLOAT && list_elem_type(arg, 1) != VAL_INT) ||
              (list_elem_type(arg, 2) != VAL_FLOAT && list_elem_type(arg, 2) != VAL_INT),
              "audio_saw", "[number freq, number duration, number amplitude]", make_list(0));
    double freq = eigs_list_float(arg, 0, __func__);
    double dur = eigs_list_float(arg, 1, __func__);
    double amp = eigs_list_float(arg, 2, __func__);
    if (g_has_error) return make_null();
    int rate = g_audio_freq > 0 ? g_audio_freq : 44100;
    int n;
    if (!audio_generator_sample_count(dur, rate, "audio_saw", &n)) return make_null();
    if (n <= 0) return make_list(0);

    Value *list = make_list(n);
    for (int i = 0; i < n; i++) {
        double t = (double)i / rate;
        double s = 2.0 * (t * freq - floor(t * freq + 0.5)) * amp;
        list_append_owned(list, make_float(eigs_math_result(s)));
    }
    return list;
}

/* audio_square of [freq, duration, amplitude] — square wave */
Value* builtin_audio_square(Value *arg) {
    STRICT_LIST_MAX(arg, 3, "audio_square");
    /* #1007 round 2, the arity/shape half — see builtin_audio_sine. */
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count < 3,
              "audio_square", "[number freq, number duration, number amplitude]", make_list(0));
    /* #1007, pointer-disclosure half. The generators BUILD their returned
     * samples out of these reads, so a type-pun here does not merely make a
     * wrong drawing call — it copies a reinterpreted `char *` into a list the
     * script can print. Executed on the parent binary,
     * `audio_sweep of ["100", 200, 0.01, 0.5, 0]` returned samples starting
     * 3.38e-314 / 3.32e-314 / 3.62e-314 on three consecutive runs: an ASLR
     * pointer value, disclosed into script-visible data and varying per run.
     * All six generators share the shape; guarding one would have left the
     * class open. */
    ARG_GUARD((list_elem_type(arg, 0) != VAL_FLOAT && list_elem_type(arg, 0) != VAL_INT) ||
              (list_elem_type(arg, 1) != VAL_FLOAT && list_elem_type(arg, 1) != VAL_INT) ||
              (list_elem_type(arg, 2) != VAL_FLOAT && list_elem_type(arg, 2) != VAL_INT),
              "audio_square", "[number freq, number duration, number amplitude]", make_list(0));
    double freq = eigs_list_float(arg, 0, __func__);
    double dur = eigs_list_float(arg, 1, __func__);
    double amp = eigs_list_float(arg, 2, __func__);
    if (g_has_error) return make_null();
    int rate = g_audio_freq > 0 ? g_audio_freq : 44100;
    int n;
    if (!audio_generator_sample_count(dur, rate, "audio_square", &n)) return make_null();
    if (n <= 0) return make_list(0);

    Value *list = make_list(n);
    for (int i = 0; i < n; i++) {
        double t = (double)i / rate;
        double s = (sin(2.0 * M_PI * freq * t) >= 0 ? 1.0 : -1.0) * amp;
        list_append_owned(list, make_float(s));
    }
    return list;
}

/* audio_sweep of [freq_start, freq_end, duration, amplitude, waveform]
   waveform: 0=sine, 1=sawtooth.  Continuous phase sweep. */
Value* builtin_audio_sweep(Value *arg) {
    STRICT_LIST_MAX(arg, 5, "audio_sweep");
    /* #1007 round 2, the arity/shape half — see builtin_audio_sine. */
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count < 5,
              "audio_sweep", "[number freq_start, number freq_end, number duration, number amplitude, number waveform]", make_list(0));
    /* #1007, pointer-disclosure half. The generators BUILD their returned
     * samples out of these reads, so a type-pun here does not merely make a
     * wrong drawing call — it copies a reinterpreted `char *` into a list the
     * script can print. Executed on the parent binary,
     * `audio_sweep of ["100", 200, 0.01, 0.5, 0]` returned samples starting
     * 3.38e-314 / 3.32e-314 / 3.62e-314 on three consecutive runs: an ASLR
     * pointer value, disclosed into script-visible data and varying per run.
     * All six generators share the shape; guarding one would have left the
     * class open. */
    ARG_GUARD((list_elem_type(arg, 0) != VAL_FLOAT && list_elem_type(arg, 0) != VAL_INT) ||
              (list_elem_type(arg, 1) != VAL_FLOAT && list_elem_type(arg, 1) != VAL_INT) ||
              (list_elem_type(arg, 2) != VAL_FLOAT && list_elem_type(arg, 2) != VAL_INT) ||
              (list_elem_type(arg, 3) != VAL_FLOAT && list_elem_type(arg, 3) != VAL_INT) ||
              (list_elem_type(arg, 4) != VAL_FLOAT && list_elem_type(arg, 4) != VAL_INT),
              "audio_sweep", "[number freq_start, number freq_end, number duration, number amplitude, number waveform]", make_list(0));
    double f0 = eigs_list_float(arg, 0, __func__);
    double f1 = eigs_list_float(arg, 1, __func__);
    double dur = eigs_list_float(arg, 2, __func__);
    double amp = eigs_list_float(arg, 3, __func__);
    int64_t wave = eigs_list_int(arg, 4, "audio_sweep");
    if (g_has_error) return make_null();
    int rate = g_audio_freq > 0 ? g_audio_freq : 44100;
    int n;
    if (!audio_generator_sample_count(dur, rate, "audio_sweep", &n)) return make_null();
    if (n <= 0) return make_list(0);

    Value *list = make_list(n);
    double phase = 0.0;
    for (int i = 0; i < n; i++) {
        double t = (double)i / n;
        double freq = f0 + (f1 - f0) * t;
        phase += freq / rate;
        if (phase > 1.0) phase -= 1.0;
        double s;
        if (wave == 0)
            s = sin(2.0 * M_PI * phase) * amp;
        else
            s = (2.0 * phase - 1.0) * amp;
        list_append_owned(list, make_float(eigs_math_result(s)));
    }
    return list;
}

/* audio_noise retains #1803's semantic protocol of sample lists of at most
 * this many values. Each list fits one physical N record, although v8's
 * generic continuation framing can also carry larger encoded values. */
#define AUDIO_NOISE_TAPE_CHUNK 2048

/* Record half: the samples as consecutive N records of at most
 * AUDIO_NOISE_TAPE_CHUNK each. The first record shorter than a full chunk
 * ends the call -- an empty one when the count is a multiple of the chunk --
 * so replay reads the call's extent off the tape, not off the count, which
 * depends on the rate audio_open negotiated. Encode draws directly so a
 * refused list allocation cannot shorten the recorded input. */

/* Replay half: one call's samples, rebuilt from its records. Returns 1 with
 * *out set -- the samples, or the null of a take that raised (its error is
 * already set) -- or 0 when the first record is a non-replayable marker, so
 * the call runs live, as TRACE_NONDET_TAKE does. A marker after the first
 * record raises instead: half a list cannot be finished from a live stream. */
static int audio_noise_take(Value **out) {
    Value *all;
    int last;
    if (!trace_replay_list_chunk("audio_noise", &all, AUDIO_NOISE_TAPE_CHUNK, NULL, &last)) return 0;
    while (all->type == VAL_LIST && last >= AUDIO_NOISE_TAPE_CHUNK) {
        Value *more;
        if (!trace_replay_list_chunk("audio_noise", &more, AUDIO_NOISE_TAPE_CHUNK, all, &last)) {
            rt_error(EK_IO, 0, "audio_noise: a recorded sample record is not replayable");
            more = make_null();
        }
        if (more->type != VAL_LIST) {
            val_decref(all);
            *out = more;
            return 1;
        }
        val_decref(more);
    }
    *out = all;
    return 1;
}

/* audio_noise of [duration, amplitude] — white noise
 *
 * Uniform between -amp and amp. (The first line above is the LSP hover text:
 * tools/gen_lsp_builtin_index.sh copies it into src/lsp_builtin_index.h.)
 *
 * #1803: the samples are a nondeterministic return. They are drawn from the
 * shared drand48 stream behind `random` (eigs_random_double), so `seed_random`
 * pins them, and they are recorded on the tape, so
 * EIGS_REPLAY serves the recorded samples. They used to come from the C
 * library's default generator (the one tools/freestanding_check.sh refuses
 * by name), seeded by main from the clock and recorded nowhere, so a replay
 * drew new samples at rc 0. #960 moved random_normal off that generator for
 * the same reason. */
Value* builtin_audio_noise(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "audio_noise");
    /* #1007 round 2, the arity/shape half — see builtin_audio_sine. */
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count < 2,
              "audio_noise", "[number duration, number amplitude]", make_list(0));
    /* #1007, pointer-disclosure half. The generators BUILD their returned
     * samples out of these reads, so a type-pun here does not merely make a
     * wrong drawing call — it copies a reinterpreted `char *` into a list the
     * script can print. Executed on the parent binary,
     * `audio_sweep of ["100", 200, 0.01, 0.5, 0]` returned samples starting
     * 3.38e-314 / 3.32e-314 / 3.62e-314 on three consecutive runs: an ASLR
     * pointer value, disclosed into script-visible data and varying per run.
     * All six generators share the shape; guarding one would have left the
     * class open. */
    ARG_GUARD((list_elem_type(arg, 0) != VAL_FLOAT && list_elem_type(arg, 0) != VAL_INT) ||
              (list_elem_type(arg, 1) != VAL_FLOAT && list_elem_type(arg, 1) != VAL_INT),
              "audio_noise", "[number duration, number amplitude]", make_list(0));
    double dur = eigs_list_float(arg, 0, __func__);
    double amp = eigs_list_float(arg, 1, __func__);
    if (g_has_error) return make_null();
    int rate = g_audio_freq > 0 ? g_audio_freq : 44100;
    int n;
    /* #1767's refusal (a duration over 30 s, or a sample count that does not
     * fit an int, raises `value`) is an argument check like the guards above,
     * and it is made BEFORE the tape seam below. A refused call records
     * nothing, so its replay must refuse it again without taking a record:
     * refused below the seam, a replay would take the NEXT call's records and
     * every audio_noise after it would be served the wrong ones. The rate
     * enters the verdict only through the int range of dur * rate, which a
     * duration within the limit breaks only above INT_MAX / 30 (about 71.6
     * MHz), so for any real device a replay refuses what the recording did. */
    if (!audio_generator_sample_count(dur, rate, "audio_noise", &n)) return make_null();
    /* The tape seam: below every refusal, because a rejected or refused call
     * is deterministic and must consume no record (#1007, #1767). Nothing
     * below it may return without the final short record, the empty answer
     * included. Replay serves the samples and their extent off the tape,
     * whatever rate audio_open negotiated; n above only decided whether to
     * refuse. */
    if (__builtin_expect(g_replay_enabled, 0)) {
        Value *taped;
        if (trace_replay_refuse_off_owner("audio_noise")) return make_null();
        if (audio_noise_take(&taped)) return taped;
    }
    Value *list = make_list(n);
    TraceSamples samples = {0};
    int recording = g_trace_enabled && !trace_host_depth;
    if (recording) trace_samples_open(&samples);
    for (int i = 0; i < n; i++) {
        double s = (eigs_random_double() * 2.0 - 1.0) * amp;
        list_append_owned(list, make_float(s));
        if (recording) {
            trace_samples_add(&samples, s);
            if ((i + 1) % AUDIO_NOISE_TAPE_CHUNK == 0) {
                trace_samples_close(&samples, "audio_noise");
                trace_samples_open(&samples);
            }
        }
    }
    if (recording) trace_samples_close(&samples, "audio_noise");
    return list;
}

/* audio_mix of [samples_a, samples_b] — add and clamp */
Value* builtin_audio_mix(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "audio_mix");
    /* #1007 round 2, the arity/shape half — see builtin_audio_sine. */
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count < 2,
              "audio_mix", "[list samples_a, list samples_b]", make_list(0));
    ARG_GUARD(list_elem_type(arg, 0) != VAL_LIST ||
              list_elem_type(arg, 1) != VAL_LIST,
              "audio_mix", "[list samples_a, list samples_b]", make_list(0));
    Value *a = list_get_ref(arg, 0);
    Value *b = list_get_ref(arg, 1);
    /* #1007, COERCION shape: a non-number ELEMENT was substituted with 0.0,
     * so a wrong-typed sample list mixed to silence and answered a valid
     * list. Checked BEFORE the output list is built so a strict raise leaks
     * nothing. The `i < count` padding of the shorter list is a documented
     * answer and is deliberately not part of this condition. */
    STRICT_REQUIRE(!gfx_list_all_num(a) || !gfx_list_all_num(b),
                   "audio_mix", "[list of numbers, list of numbers]");
    int n = a->data.list.count > b->data.list.count ? a->data.list.count : b->data.list.count;

    Value *out = make_list(n);
    for (int i = 0; i < n; i++) {
        double sa = (i < a->data.list.count && (list_elem_type(a, i) == VAL_FLOAT || list_elem_type(a, i) == VAL_INT)) ? eigs_list_float(a, i, "audio_mix") : 0;
        double sb = (i < b->data.list.count && (list_elem_type(b, i) == VAL_FLOAT || list_elem_type(b, i) == VAL_INT)) ? eigs_list_float(b, i, "audio_mix") : 0;
        if (g_has_error) { val_decref(out); return make_list(0); }
        double mixed = sa + sb;
        if (mixed > 1.0) mixed = 1.0;
        if (mixed < -1.0) mixed = -1.0;
        list_append_owned(out, make_float(mixed));
    }
    return out;
}

/* audio_gain of [samples, volume] — scale and clamp */
Value* builtin_audio_gain(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "audio_gain");
    /* #1007 round 2, the arity/shape half — see builtin_audio_sine. */
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count < 2,
              "audio_gain", "[list samples, number volume]", make_list(0));
    ARG_GUARD(list_elem_type(arg, 0) != VAL_LIST, "audio_gain",
              "[list samples, number volume]", make_list(0));
    Value *samples = list_get_ref(arg, 0);
    /* #1007, COERCION shape: a non-number ELEMENT was substituted with 0.0.
     * Checked before the output list is built so a strict raise leaks
     * nothing. */
    STRICT_REQUIRE(!gfx_list_all_num(samples), "audio_gain",
                   "[list of numbers, number volume]");
    /* #1007: the SEVENTH member of the disclosure family, and the one that
     * survived the first pass because the fix was written from the six
     * generators rather than from a sweep. `vol` multiplies every sample and
     * lands in the returned list, so a string here put a reinterpreted
     * `char *` into script-visible data exactly as audio_sweep did. Note the
     * element read on the next line was ALREADY type-checked — the argument
     * beside it was not, which is the same next-line asymmetry as gfx_open. */
    ARG_GUARD((list_elem_type(arg, 1) != VAL_FLOAT && list_elem_type(arg, 1) != VAL_INT),
              "audio_gain", "[samples, number volume]", make_list(0));
    double vol = eigs_list_float(arg, 1, "audio_gain");
    if (g_has_error) return make_list(0);
    int n = samples->data.list.count;

    Value *out = make_list(n);
    for (int i = 0; i < n; i++) {
        double s = ((list_elem_type(samples, i) == VAL_FLOAT || list_elem_type(samples, i) == VAL_INT)) ? eigs_list_float(samples, i, "audio_gain") : 0;
        if (g_has_error) { val_decref(out); return make_list(0); }
        s *= vol;
        if (s > 1.0) s = 1.0;
        if (s < -1.0) s = -1.0;
        list_append_owned(out, make_float(s));
    }
    return out;
}

/* audio_envelope of [samples, attack, decay, sustain_level, release] — ADSR */
Value* builtin_audio_envelope(Value *arg) {
    STRICT_LIST_MAX(arg, 5, "audio_envelope");
    /* #1007 round 2, the arity/shape half — see builtin_audio_sine. */
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count < 5,
              "audio_envelope", "[list samples, number attack, number decay, number sustain, number release]", make_list(0));
    /* #1007, pointer-disclosure half. The generators BUILD their returned
     * samples out of these reads, so a type-pun here does not merely make a
     * wrong drawing call — it copies a reinterpreted `char *` into a list the
     * script can print. Executed on the parent binary,
     * `audio_sweep of ["100", 200, 0.01, 0.5, 0]` returned samples starting
     * 3.38e-314 / 3.32e-314 / 3.62e-314 on three consecutive runs: an ASLR
     * pointer value, disclosed into script-visible data and varying per run.
     * All six generators share the shape; guarding one would have left the
     * class open. */
    ARG_GUARD((list_elem_type(arg, 1) != VAL_FLOAT && list_elem_type(arg, 1) != VAL_INT) ||
              (list_elem_type(arg, 2) != VAL_FLOAT && list_elem_type(arg, 2) != VAL_INT) ||
              (list_elem_type(arg, 3) != VAL_FLOAT && list_elem_type(arg, 3) != VAL_INT) ||
              (list_elem_type(arg, 4) != VAL_FLOAT && list_elem_type(arg, 4) != VAL_INT),
              "audio_envelope", "[samples, number attack, number decay, number sustain, number release]", make_list(0));
    ARG_GUARD(list_elem_type(arg, 0) != VAL_LIST, "audio_envelope",
              "[list samples, number attack, number decay, number sustain, number release]",
              make_list(0));
    Value *samples = list_get_ref(arg, 0);
    /* #1007, COERCION shape: a non-number ELEMENT was substituted with 0.0.
     * Checked before the output list is built so a strict raise leaks
     * nothing. */
    STRICT_REQUIRE(!gfx_list_all_num(samples), "audio_envelope",
                   "[list of numbers, number attack, number decay, number sustain, number release]");
    double attack = eigs_list_float(arg, 1, __func__);
    double decay = eigs_list_float(arg, 2, __func__);
    double sustain = eigs_list_float(arg, 3, __func__);
    double release = eigs_list_float(arg, 4, __func__);

    int n = samples->data.list.count;
    int rate = g_audio_freq > 0 ? g_audio_freq : 44100;
    if (g_has_error) return make_null();
    int64_t a_samples, d_samples, r_samples;
    if (!eigs_slot_magnitude(slot_from_f64(attack * rate), INT_MIN, INT_MAX,
                             &a_samples, "audio_envelope") ||
        !eigs_slot_magnitude(slot_from_f64(decay * rate), INT_MIN, INT_MAX,
                             &d_samples, "audio_envelope") ||
        !eigs_slot_magnitude(slot_from_f64(release * rate), INT_MIN, INT_MAX,
                             &r_samples, "audio_envelope")) return make_null();
    /* Wider intermediates keep two valid C-int durations from overflowing
     * while locating the sustain/release boundaries. */
    int64_t s_start = a_samples + d_samples;
    int64_t r_start = (int64_t)n - r_samples;
    if (r_start < s_start) r_start = s_start;

    Value *out = make_list(n);
    for (int i = 0; i < n; i++) {
        double env;
        if (i < a_samples) {
            /* Attack: 0 -> 1 */
            env = (a_samples > 0) ? (double)i / a_samples : 1.0;
        } else if (i < s_start) {
            /* Decay: 1 -> sustain */
            double frac = (d_samples > 0) ? (double)(i - a_samples) / d_samples : 1.0;
            env = 1.0 - (1.0 - sustain) * frac;
        } else if (i < r_start) {
            /* Sustain */
            env = sustain;
        } else {
            /* Release: sustain -> 0 */
            double frac = (r_samples > 0) ? (double)(i - r_start) / r_samples : 1.0;
            env = sustain * (1.0 - frac);
        }
        double s = ((list_elem_type(samples, i) == VAL_FLOAT || list_elem_type(samples, i) == VAL_INT)) ? eigs_list_float(samples, i, __func__) : 0;
        if (g_has_error) { val_decref(out); return make_null(); }
        s *= env;
        list_append_owned(out, make_float(eigs_math_result(s)));
    }
    return out;
}

/* The complete caller census is gfx_fb and ppu_render_frame (round e).
 * Every call tests g_has_error before publishing the byte or its effects. */
static uint8_t gfx_byte_at(const Value *buffer, int64_t index, const char *who) {
    /* Packed storage validates byte values on assignment. The renderer
     * still owns the bounds check for each computed address. */
    if (buffer->type == VAL_BYTES) {
        if (index < 0 || index >= buffer->data.bytes.count) {
            rt_error(EK_INDEX, 0, "%s: byte_buffer index out of range", who);
            return 0;
        }
        return buffer->data.bytes.data[index];
    }
    uint8_t byte = 0;
    (void)buffer_byte_at(buffer, index, &byte, who);
    return byte;
}

/* Inverse mapping keeps the long-double tie decision. The source index
 * is then an integer below a positive C-int dimension, exact in double. */
static int gfx_fb_source_index(int pixel, double origin, double scale,
                               int64_t limit, int64_t *index) {
    long double cell = ceill(((long double)pixel+0.5L-origin)/scale)-1;
    return cell >= 0 && cell < limit && FLOAT_TO_INT_TRUNC_CHECKED(cell, int64_t, index);
}

/* gfx_fb of [buffer, width, height, x, y, scale]
 * Blit a framebuffer (VAL_BUFFER of width*height palette indices 0-3) to the
 * renderer as a scaled texture.  One C call replaces width*height draw calls.
 * Palette: 0 → white (0xFF), 1 → light (0xAA), 2 → dark (0x55), 3 → black (0x00). */
Value* builtin_gfx_fb(Value *arg) {
    STRICT_LIST_MAX(arg, 6, "gfx_fb");
    /* Argument shape BEFORE the renderer/symbol check, the [135] rule: the
     * five geometry elements were read unchecked while the buffer beside
     * them was type-checked one line down. */
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count < 6
              || !list_get_ref(arg, 0)
              || list_elem_type(arg, 0) != VAL_BUFFER
              || !gfx_nums(arg, 1, 6),
              "gfx_fb",
              "[buffer fb, number w, number h, number x, number y, number scale]",
              make_null());
    Value *buf = list_get_ref(arg, 0);
    int64_t wi, hi;
    if (!eigs_list_int_range(arg, 1, INT_MIN, INT_MAX, &wi, __func__) ||
        !eigs_list_int_range(arg, 2, INT_MIN, INT_MAX, &hi, __func__)) return make_null();
    double dx = eigs_list_float(arg, 3, __func__);
    if (g_has_error) return make_null();
    double dy = eigs_list_float(arg, 4, __func__);
    if (g_has_error) return make_null();
    double scale = eigs_list_float(arg, 5, __func__);
    if (g_has_error) return make_null();
    if (wi <= 0 || hi <= 0 || scale <= 0) return make_null(); /* degenerate framebuffer geometry. */
    int64_t total = wi*hi;
    ARG_GUARD(total > buf->data.buffer.count, "gfx_fb", "len of fb >= w * h", make_null());
    if (!g_renderer || !p_SDL_CreateTexture || !p_SDL_UpdateTexture || !p_SDL_RenderCopy)
        return make_null(); /* no renderer or optional texture API. */
    int w = EIGS_NARROW(int, wi), h = EIGS_NARROW(int, hi);
    /* Preserve the source layout and validate every source byte, even if
     * clipping later hides it. Q1 requires an exact byte at the data boundary. */
    static const Uint32 palette[4] = {0xFFFFFFFF, 0xFFAAAAAA, 0xFF555555, 0xFF000000};
    Uint32 *pixels = xmalloc_array(EIGS_NARROW(size_t, total), sizeof *pixels);
    for (int64_t i = 0; i < total; ++i) {
        int idx = gfx_byte_at(buf, i, __func__);
        if (g_has_error) { free(pixels); return make_null(); }
        pixels[i] = palette[idx & 3];
    }
    EigsRect area = gfx_drawable(); EigsShape shape;
    if (!gfx_rect_ld(dx, dy, wi*(long double)scale, hi*(long double)scale, &area, &shape, __func__)) {
        free(pixels); return make_null();
    }
    if (shape.empty) { free(pixels); return make_null(); } /* source is valid but destination has no visible pixels. */
    long double rx = roundl(dx), ry = roundl(dy);
    long double rw = roundl((long double)dx+wi*(long double)scale)-rx;
    long double rh = roundl((long double)dy+hi*(long double)scale)-ry;
    if (scale == floor(scale) && rx >= area.x && ry >= area.y &&
        rx+rw <= (long double)area.x+area.w && ry+rh <= (long double)area.y+area.h &&
        rw > 0 && rh > 0 && rw <= INT_MAX && rh <= INT_MAX && wi <= INT_MAX/EIGS_NARROW(int, sizeof *pixels)) {
        if (!g_fb_texture || g_fb_w != w || g_fb_h != h) {
            if (g_fb_texture) p_SDL_DestroyTexture(g_fb_texture);
            g_fb_texture = p_SDL_CreateTexture(g_renderer, MY_SDL_PIXELFORMAT_ARGB8888,
                                              MY_SDL_TEXTUREACCESS_STREAMING, w, h);
            if (!g_fb_texture) { free(pixels); return make_null(); } /* SDL texture allocation failed. */
            g_fb_w = w; g_fb_h = h;
        }
        if (!gfx_texture_blend(g_fb_texture, "gfx_fb")) { free(pixels); return make_null(); }
        p_SDL_UpdateTexture(g_fb_texture, NULL, pixels, w*EIGS_NARROW(int, sizeof *pixels));
        SDL_Rect dst = {0, 0, 0, 0};
        /* Already integral and inside the C-int area: narrowing to double is exact. */
        (void)FLOAT_TO_INT_ROUND_CLAMP_BETWEEN(rx, int, area.x, area.x+area.w, &dst.x);
        (void)FLOAT_TO_INT_ROUND_CLAMP_BETWEEN(ry, int, area.y, area.y+area.h, &dst.y);
        (void)FLOAT_TO_INT_ROUND_CLAMP_BETWEEN(rw, int, 0, area.w, &dst.w);
        (void)FLOAT_TO_INT_ROUND_CLAMP_BETWEEN(rh, int, 0, area.h, &dst.h);
        p_SDL_RenderCopy(g_renderer, g_fb_texture, NULL, &dst);
    } else {
        /* A destination outside SDL's integer rectangle domain is sampled
         * only over visible pixels. Inverse source mapping avoids clipping
         * and stretching the complete source into the visible destination.
         * ceil(pixel+0.5)-1 selects the source cell whose independently
         * rounded right edge contains this pixel, including exact Q4 ties. */
        for (int y = shape.y; y < shape.y+shape.h; ++y) {
            int64_t sy;
            if (!gfx_fb_source_index(y, dy, scale, hi, &sy)) continue;
            const Uint32 *row = pixels + sy*wi;
            int x = shape.x;
            while (x < shape.x+shape.w) {
                int64_t sx;
                if (!gfx_fb_source_index(x, dx, scale, wi, &sx)) { ++x; continue; }
                Uint32 pixel = row[sx];
                int end = x+1;
                while (end < shape.x+shape.w) {
                    int64_t next;
                    if (!gfx_fb_source_index(end, dx, scale, wi, &next) || row[next] != pixel) break;
                    ++end;
                }
                p_SDL_SetRenderDrawColor(g_renderer, (pixel>>16)&255, (pixel>>8)&255, pixel&255, 255);
                SDL_Rect run = {x, y, end-x, 1};
                p_SDL_RenderFillRect(g_renderer, &run);
                x = end;
            }
        }
    }
    free(pixels);
    return make_null(); /* graphics commands return null. */
}

/* ================================================================
 * ppu_render_frame of [mem_buf, fb_buf]
 * Full Game Boy PPU rendering in C — all 144 scanlines, BG + window + sprites.
 * mem_buf: VAL_BYTES or VAL_BUFFER of at least 65536 (Game Boy memory map)
 * fb_buf:  VAL_BUFFER of 23040 (160x144 framebuffer, palette indices 0-3)
 * Reads LCDC, scroll, palette, VRAM, OAM registers directly from mem_buf.
 * ================================================================ */
Value* builtin_ppu_render_frame(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "ppu_render_frame");
    /* #1007: a wrong-typed or undersized buffer used to answer null and
     * render nothing, which in an emulator presents as a black screen with
     * no diagnostic anywhere. */
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count < 2,
              "ppu_render_frame", "[buffer mem, buffer fb]", make_null());
    Value *mem_v = list_get_ref(arg, 0);
    Value *fb_v  = list_get_ref(arg, 1);
    int mem_size = mem_v && mem_v->type == VAL_BYTES ? mem_v->data.bytes.count :
                   mem_v && mem_v->type == VAL_BUFFER ? mem_v->data.buffer.count : 0;
    ARG_GUARD(mem_size < 65536,
              "ppu_render_frame", "[buffer mem of at least 65536, buffer fb]",
              make_null());
    ARG_GUARD(!fb_v || fb_v->type != VAL_BUFFER
              || fb_v->data.buffer.count < 23040,
              "ppu_render_frame", "[buffer mem, buffer fb of at least 23040]",
              make_null());

    double *fb  = fb_v->data.buffer.data;

    int lcdc = gfx_byte_at(mem_v, 0xFF40, __func__);
    if (g_has_error) return make_null();
    if (!(lcdc & 0x80)) {
        /* LCD off — blank */
        for (int i = 0; i < 23040; i++) fb[i] = 0;
        return make_null(); /* the LCD is off, so the frame was blanked; ppu_render_frame answers null on every path -- this is the return value, not a stand-in for a rejected argument */
    }

    int scy = gfx_byte_at(mem_v, 0xFF42, __func__);
    if (g_has_error) return make_null();
    int scx = gfx_byte_at(mem_v, 0xFF43, __func__);
    if (g_has_error) return make_null();
    int bgp_raw = gfx_byte_at(mem_v, 0xFF47, __func__);
    if (g_has_error) return make_null();
    int obp0_raw = gfx_byte_at(mem_v, 0xFF48, __func__);
    if (g_has_error) return make_null();
    int obp1_raw = gfx_byte_at(mem_v, 0xFF49, __func__);
    if (g_has_error) return make_null();
    int wy = gfx_byte_at(mem_v, 0xFF4A, __func__);
    if (g_has_error) return make_null();
    int wx = gfx_byte_at(mem_v, 0xFF4B, __func__);
    if (g_has_error) return make_null();

    /* Decode palettes */
    int bgp[4]  = { bgp_raw & 3, (bgp_raw >> 2) & 3, (bgp_raw >> 4) & 3, (bgp_raw >> 6) & 3 };
    int obp0[4] = { obp0_raw & 3, (obp0_raw >> 2) & 3, (obp0_raw >> 4) & 3, (obp0_raw >> 6) & 3 };
    int obp1[4] = { obp1_raw & 3, (obp1_raw >> 2) & 3, (obp1_raw >> 4) & 3, (obp1_raw >> 6) & 3 };

    int bg_map_base  = (lcdc & 0x08) ? 0x9C00 : 0x9800;
    int win_map_base = (lcdc & 0x40) ? 0x9C00 : 0x9800;
    int unsigned_mode = (lcdc & 0x10) != 0;
    int sprite_h = (lcdc & 0x04) ? 16 : 8;
    int bg_en  = lcdc & 0x01;
    int spr_en = lcdc & 0x02;
    /* On DMG, LCDC bit 0 disables the window as well as the BG — keep in
     * lockstep with the script PPU twin (DMG src/ppu.eigs, DMG#31). */
    int win_en = bg_en && (lcdc & 0x20);

    /* Per-scanline BG priority for sprite compositing */
    uint8_t bg_pri[160];

    /* Window internal line counter: advances only on scanlines where the
     * window actually renders (DMG#18) — `ly - wy` is wrong when the
     * window is toggled or WY changes mid-frame. Kept in lockstep with
     * the script-PPU twin (DMG src/ppu.eigs). */
    int win_line = 0;

    for (int ly = 0; ly < 144; ly++) {
        int base = ly * 160;

        /* ---- Background ---- */
        if (bg_en) {
            int bg_y = (ly + scy) & 0xFF;
            int tile_row = bg_y & 7;
            int map_row = (bg_y >> 3) * 32;
            int prev_tile_x = -1;
            int tile_lo = 0, tile_hi = 0;

            for (int px = 0; px < 160; px++) {
                int bg_x = (px + scx) & 0xFF;
                int tile_x = bg_x >> 3;

                if (tile_x != prev_tile_x) {
                    prev_tile_x = tile_x;
                    int tile_num = gfx_byte_at(mem_v, bg_map_base + map_row + tile_x, __func__);
                    if (g_has_error) return make_null();
                    int tile_addr;
                    if (unsigned_mode)
                        tile_addr = 0x8000 + tile_num * 16 + tile_row * 2;
                    else
                        tile_addr = (tile_num >= 128)
                            ? 0x8800 + (tile_num - 128) * 16 + tile_row * 2
                            : 0x9000 + tile_num * 16 + tile_row * 2;
                    tile_lo = gfx_byte_at(mem_v, tile_addr, __func__);
                    if (g_has_error) return make_null();
                    tile_hi = gfx_byte_at(mem_v, tile_addr + 1, __func__);
                    if (g_has_error) return make_null();
                }

                int bit = 7 - (bg_x & 7);
                int cid = ((tile_hi >> bit) & 1) << 1 | ((tile_lo >> bit) & 1);
                fb[base + px] = bgp[cid];
                bg_pri[px] = EIGS_NARROW(uint8_t, cid);
            }
        } else {
            for (int px = 0; px < 160; px++) {
                fb[base + px] = 0;
                bg_pri[px] = 0;
            }
        }

        /* ---- Window ---- */
        if (win_en && ly >= wy && wx <= 166) {
            int win_y = win_line++;
            int win_row = win_y & 7;
            int win_map_row = (win_y >> 3) * 32;
            int start_x = wx - 7;
            if (start_x < 0) start_x = 0;
            int prev_wtx = -1;
            int wtile_lo = 0, wtile_hi = 0;

            for (int sx = start_x; sx < 160; sx++) {
                int win_x = sx - (wx - 7);
                int wtx = win_x >> 3;
                if (wtx != prev_wtx) {
                    prev_wtx = wtx;
                    int wtn = gfx_byte_at(mem_v, win_map_base + win_map_row + wtx, __func__);
                    if (g_has_error) return make_null();
                    int wta;
                    if (unsigned_mode)
                        wta = 0x8000 + wtn * 16 + win_row * 2;
                    else
                        wta = (wtn >= 128)
                            ? 0x8800 + (wtn - 128) * 16 + win_row * 2
                            : 0x9000 + wtn * 16 + win_row * 2;
                    wtile_lo = gfx_byte_at(mem_v, wta, __func__);
                    if (g_has_error) return make_null();
                    wtile_hi = gfx_byte_at(mem_v, wta + 1, __func__);
                    if (g_has_error) return make_null();
                }
                int wbit = 7 - (win_x & 7);
                int wcid = ((wtile_hi >> wbit) & 1) << 1 | ((wtile_lo >> wbit) & 1);
                fb[base + sx] = bgp[wcid];
                bg_pri[sx] = EIGS_NARROW(uint8_t, wcid);
            }
        }

        /* ---- Sprites ---- */
        if (spr_en) {
            /* Collect sprites on this scanline (max 10) */
            typedef struct { int sx, sy, tile, flags, oam_idx; } SprEntry;
            SprEntry sprites[10];
            int spr_count = 0;

            for (int i = 0; i < 40 && spr_count < 10; i++) {
                int oam = 0xFE00 + i * 4;
                int sy = gfx_byte_at(mem_v, oam, __func__) - 16;
                if (g_has_error) return make_null();
                int sx = gfx_byte_at(mem_v, oam + 1, __func__) - 8;
                if (g_has_error) return make_null();
                if (ly >= sy && ly < sy + sprite_h) {
                    sprites[spr_count].sx = sx;
                    sprites[spr_count].sy = sy;
                    sprites[spr_count].tile = gfx_byte_at(mem_v, oam + 2, __func__);
                    if (g_has_error) return make_null();
                    sprites[spr_count].flags = gfx_byte_at(mem_v, oam + 3, __func__);
                    if (g_has_error) return make_null();
                    sprites[spr_count].oam_idx = i;
                    spr_count++;
                }
            }

            /* Sort by X (insertion sort, stable) */
            for (int i = 1; i < spr_count; i++) {
                SprEntry tmp = sprites[i];
                int j = i;
                while (j > 0 && sprites[j-1].sx > tmp.sx) {
                    sprites[j] = sprites[j-1];
                    j--;
                }
                sprites[j] = tmp;
            }

            /* Render in reverse (higher priority overwrites) */
            for (int si = spr_count - 1; si >= 0; si--) {
                int sx = sprites[si].sx;
                int sy = sprites[si].sy;
                int tile = sprites[si].tile;
                int flags = sprites[si].flags;
                int bg_over = flags & 0x80;
                int y_flip  = flags & 0x40;
                int x_flip  = flags & 0x20;
                int *spal = (flags & 0x10) ? obp1 : obp0;

                int row = ly - sy;
                if (y_flip) row = (sprite_h - 1) - row;
                if (sprite_h == 16) {
                    tile &= 0xFE;
                    if (row >= 8) { tile++; row -= 8; }
                }

                int taddr = 0x8000 + tile * 16 + row * 2;
                int slo = gfx_byte_at(mem_v, taddr, __func__);
                if (g_has_error) return make_null();
                int shi = gfx_byte_at(mem_v, taddr + 1, __func__);
                if (g_has_error) return make_null();

                for (int col = 0; col < 8; col++) {
                    int scr_x = sx + col;
                    if (scr_x < 0 || scr_x >= 160) continue;
                    int bit = x_flip ? col : (7 - col);
                    int cid = ((shi >> bit) & 1) << 1 | ((slo >> bit) & 1);
                    if (cid == 0) continue; /* transparent */
                    if (bg_over && bg_pri[scr_x] != 0) continue;
                    fb[base + scr_x] = spal[cid];
                }
            }
        }
    }
    return make_null(); /* ppu_render_frame answers null on every path -- this is the return value, not a stand-in for a rejected argument */
}

void register_gfx_builtins(Env *env) {
    /* Expanded from ext_names.h — the shared name list the linter's E003
     * binding base also expands, so registration and name-resolution
     * cannot drift. Add a builtin there, not here. */
#define X(name, fn) env_set_local_owned(env, #name, make_builtin(fn));
    EIGS_GFX_BUILTINS(X)
#undef X
}

#endif /* EIGENSCRIPT_EXT_GFX */
