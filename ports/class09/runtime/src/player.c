/* Class of '09 runtime: the whole game (menus, scenes, cutscenes, saves, endings tracker) on SDL2 + mpg123 + pl_mpeg.
 *
 * Desktop: player <assets_dir> [label] [--shots t1,t2,...] [--scenetest]
 *          (no label = boot like the game: logo splash, main menu)
 * PSP:     assets next to EBOOT.PBP. A file named "scenetest" there runs the every-scene load/memory test instead.
 *
 * All Ren'Py semantics were resolved offline (tools/extract.py -> .tl timelines); here we interpolate keyframes and
 * draw quads. Scene clock = audio-device time (see PLAN.md "Timing model").
 *
 * PSP notes (why things are the way they are):
 *  - textures are padded to powers of two and capped at 512x512, so images arrive cropped to their visible box
 *    (images/crop.txt) and opaque ones are uploaded as 16-bit 565;
 *  - the SDL2 PSP renderer takes BGR565, not RGB565: we pick the 565 order the renderer lists, else SDL converts
 *    every upload in software (~30 ms per video frame);
 *  - textures are cached across scenes with a byte budget, so consecutive scenes sharing a background don't reload;
 *  - buttons are read with sceCtrl directly (SDL's PSP controller mapping is not something to rely on).
 */
#if defined(__PSP__) && !defined(_PSP_FW_VERSION)
#define _PSP_FW_VERSION 600 /* full SceUtilitySavedataParam: firmware 2.00+ layout */
#endif
#include <SDL.h>
#include <mpg123.h>
#include <stdio.h>
#include <errno.h>
#include <dirent.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdarg.h>
#include <ctype.h>
#include <unistd.h> /* getcwd, read */
#include <fcntl.h>
#include <time.h>
#include <sys/stat.h>

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#include "stb_image.h"
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"
#define PL_MPEG_IMPLEMENTATION
#include "pl_mpeg.h"
#ifdef __PSP__
#include "psp_avc.h"
#include <malloc.h>
#endif
#ifdef __PSP__
#include <pspkernel.h>
#include <psppower.h>
#include <pspsuspend.h>
#include <pspctrl.h>
#include <pspdisplay.h>
#include <pspge.h>
#include <psputility.h>
#include <malloc.h>
PSP_HEAP_SIZE_KB(-1024); /* all free RAM minus 1 MB for the system */
#endif

#define SCREEN_W 480
#define SCREEN_H 272
#define VS 0.25f /* virtual (1920x1080) -> screen */
#define Y_OFF 1
#define RATE 44100
/* say-screen layout, measured from Ren'Py reference frames (1080p values / 4) */
#define NAME_X 90
#define NAME_Y 189
#define DLG_X 80
#define DLG_Y 214
#define DLG_W 286
#define DLG_PITCH 15
#define TEX_BUDGET (2 * 1024 * 1024) /* cached scene textures kept beyond the current scene's own */

static char g_assets[512];
/* which game this is: game.txt next to the EBOOT (converter/profiles.py write_game_txt). The defaults are the first
 * game's, so an install made by converter 1.x (no game.txt) behaves exactly as before. */
static char g_profile[16] = "c09", g_game_id[16] = "CLASSOF09", g_title[64] = "Class of '09";
static int reup; /* profile "reup": Class of '09: The Re-Up */
static int flip; /* profile "flip": Class of '09: The Flip Side */
#ifdef __PSP__
/* device the game runs from: "ms0:" on a memory stick, "ef0:" on a PSP Go's internal storage. Syncing "ms0:"
 * there flushes nothing, so the log and the crash guard were lost on every crash. Set from getcwd() in main. */
static char g_dev[16] = "ms0:";
static void dev_sync(void) { sceIoSync(g_dev, 0); }
static void dev_init(void) {
    char cwd[256];
    if (getcwd(cwd, sizeof cwd)) { char *c = strchr(cwd, ':'); if (c && c - cwd < (int)sizeof g_dev - 1) snprintf(g_dev, sizeof g_dev, "%.*s", (int)(c - cwd + 1), cwd); }
}
#endif

/* the audio thread (a music file that fails to reopen) and the preload thread log too: on the PSP every line closes
 * and reopens the file, so two threads at once, or a line while sleep has the log closed, would use a freed FILE */
static SDL_mutex *log_mx; /* created in main before any other thread starts */
static void log_lock(void) { if (log_mx) SDL_LockMutex(log_mx); }
static void log_unlock(void) { if (log_mx) SDL_UnlockMutex(log_mx); }
/* The PSP: lines collect here and the file is open only while they are written. A real console allows few open files at
 * once (about 8; PPSSPP does not mind), and each write closes and syncs the file anyway: a crash powers the PSP off
 * before the memory stick's directory is updated. What cannot be written (asleep, no file to be had) waits. */
static char log_buf[6144]; static int log_n, log_on;
static void log_add(const char *fmt, va_list ap) { /* log locked */
#ifdef __PSP__
    if (log_n > (int)sizeof log_buf - 512) log_n = 0; /* never written: keep the newest */
    int k = vsnprintf(log_buf + log_n, sizeof log_buf - (size_t)log_n, fmt, ap);
    if (k > 0) { log_n += k; if (log_n > (int)sizeof log_buf - 1) log_n = (int)sizeof log_buf - 1; }
#else
    vfprintf(stderr, fmt, ap);
#endif
}
static void log_write(void) { /* log locked */
#ifdef __PSP__
    if (!log_on || !log_n) return;
    FILE *f = fopen("player.log", "a"); if (!f) return;
    int ok = fwrite(log_buf, 1, (size_t)log_n, f) == (size_t)log_n;
    fclose(f); dev_sync();
    if (ok) log_n = 0;
#endif
}
static void logf_(const char *fmt, ...) {
    log_lock();
    va_list ap; va_start(ap, fmt); log_add(fmt, ap); va_end(ap);
    log_write();
    log_unlock();
}
/* a routine line (the 10 s perf report): written along with the next logf_ line or at the exit. Writing the file for it
 * stalled a frame in the middle of play, every 10 seconds */
static void logq_(const char *fmt, ...) {
    log_lock();
    va_list ap; va_start(ap, fmt); log_add(fmt, ap); va_end(ap);
#ifdef __PSP__
    if (log_n > (int)sizeof log_buf - 1024) log_write();
#endif
    log_unlock();
}
static volatile int log_late;
static void log_flush(void) { /* the background thread, after a scene load; and before the exit */
    log_lock(); log_late = 0; log_write(); log_unlock();
}
#ifdef __PSP__
static volatile int pw_req, pw_ack, pw_resumed, pw_timeout; /* PSP sleep handshake, see power_cb */
static int wake_card_ms; /* how long the card took to come back after the last wake (logged) */
static int wake_pause; /* woke from sleep mid-scene: open the pause menu instead of carrying on mid-line */
#endif
static void die(const char *fmt, ...) __attribute__((noreturn));
static int script_state(void); static int script_sel(void);
#ifdef __PSP__
static void (*die_cleanup)(void); /* set in main: releases the Media Engine decoder (exiting with it set up crashes) */
#endif
static void die(const char *fmt, ...) {
    va_list ap; va_start(ap, fmt); log_add(fmt, ap); va_end(ap); /* not locked: whoever holds the log may be stuck */
#ifdef __PSP__
    log_write();
    if (die_cleanup) { void (*c)(void) = die_cleanup; die_cleanup = NULL; c(); }
    sceKernelExitGame();
#endif
    exit(1);
}
/* local date and time as the console's settings say. Not localtime(): the SDK hands newlib the console's "daylight
 * saving: on" as a rule with the American dates, so for the rest of the year, and in the south, it showed an hour less
 * than the console's own clock. 12 or 24 hours as set in the XMB (the desktop build: 12) */
static int clock_24;
static struct tm *local_tm(time_t t) {
#ifdef __PSP__
    static int off = 1 << 30; /* read once: the settings cannot change while a game runs */
    if (off == 1 << 30) {
        int zone = 0, dst = 0, fmt = PSP_SYSTEMPARAM_TIME_FORMAT_12HR; /* zone: minutes east of UTC */
        if (sceUtilityGetSystemParamInt(PSP_SYSTEMPARAM_ID_INT_TIMEZONE, &zone) < 0) zone = 0;
        if (sceUtilityGetSystemParamInt(PSP_SYSTEMPARAM_ID_INT_DAYLIGHTSAVINGS, &dst) < 0) dst = 0;
        sceUtilityGetSystemParamInt(PSP_SYSTEMPARAM_ID_INT_TIME_FORMAT, &fmt);
        off = zone * 60 + (dst == PSP_SYSTEMPARAM_DAYLIGHTSAVINGS_SAVING ? 3600 : 0);
        clock_24 = fmt == PSP_SYSTEMPARAM_TIME_FORMAT_24HR;
    }
    t += off;
    return gmtime(&t);
#else
    return localtime(&t);
#endif
}
/* "date" (strftime, may be empty) and the time: "Dec 22 2026, 9:05 PM"; "" if t is no valid time */
static void time_text(char *out, size_t n, const char *date, time_t t) {
    struct tm *tm = local_tm(t); char f[64];
    out[0] = 0; if (!tm) return;
    int h = tm->tm_hour % 12;
    if (clock_24) snprintf(f, sizeof f, "%s%%H:%%M", date); else snprintf(f, sizeof f, "%s%d:%%M %%p", date, h ? h : 12);
    if (!strftime(out, n, f, tm)) out[0] = 0;
}
static double now_s(void) { return SDL_GetPerformanceCounter() / (double)SDL_GetPerformanceFrequency(); }
/* heap use for the log: in use now and the highest seen (sampled at scene loads, video starts and perf lines).
 * A PSP-1000 gives the game about 24 MB in all, a PSP-2000 and later about 52 MB (MEMSIZE in PARAM.SFO). */
#ifdef __PSP__
static size_t heap_total; /* what malloc could hand out at the start (measured in main) */
/* what is left of it. mallinfo's own "free" counts only memory already claimed from the system, so early in a run it
 * read a few hundred KB with 10 MB still to be had */
static long heap_left(void) { struct mallinfo mi = mallinfo(); return (long)heap_total - (long)mi.uordblks; }
#else
static long heap_left(void) { return 64L << 20; }
#endif
static const char *heap_note(void) {
    static char b[80];
#ifdef __PSP__
    static int peak;
    struct mallinfo mi = mallinfo();
    if (mi.uordblks > peak) peak = mi.uordblks;
    snprintf(b, sizeof b, ", heap %d KB (peak %d KB)", mi.uordblks / 1024, peak / 1024);
#else
    b[0] = 0;
#endif
    return b;
}

/* original game-relative path -> converted asset path (mirror of tools/assets.py out_name) */
static void asset_rel(char *out, size_t n, const char *rel) {
    size_t k = 0;
    for (const char *s = rel; *s && k < n - 6; s++) {
        if (s[0] == '%' && s[1] == '2' && s[2] == '0') { out[k++] = '_'; s += 2; continue; }
        out[k++] = *s == ' ' ? '_' : (char)tolower((unsigned char)*s);
    }
    out[k] = 0;
    char *dot = strrchr(out, '.');
    if (dot && (!strcmp(dot, ".jpg") || !strcmp(dot, ".jpeg") || !strcmp(dot, ".webp"))) strcpy(dot, ".png");
}
static void asset_path(char *out, size_t n, const char *rel) {
    char r[400]; asset_rel(r, sizeof r, rel);
    snprintf(out, n, "%s/%s", g_assets, r);
}
static int file_exists(const char *p) { FILE *f = fopen(p, "rb"); if (f) fclose(f); return f != NULL; }

/* ---------------------------------------------------------------- data.pak: every timeline and texture in one file
 * Memory sticks store files in 32 KB clusters, so ~500 small files wasted ~9 MB of card space, and each scene load
 * opened one file per image. tools/pack.py stores the files' bytes unchanged:
 *   "C9PK", u32 count, u32 index bytes, then the index: count x {u32 offset, u32 size, name, NUL},
 *   names relative to the assets folder with '/', sorted bytewise; then the data.
 * Files not in the pack are read from the folder as before (desktop builds, or a hand-copied fix). */
typedef struct { const char *name; Uint32 off, size; } PakEnt;
static PakEnt *pak; static int npak; static char *pak_index; static FILE *pak_f; static SDL_mutex *pak_mx;
static char pak_path[600];
static int pak_cmp(const void *a, const void *b) { return strcmp(((const PakEnt *)a)->name, ((const PakEnt *)b)->name); }
static void pak_init(void) {
    pak_mx = SDL_CreateMutex();
    snprintf(pak_path, sizeof pak_path, "%s/data.pak", g_assets);
    FILE *f = fopen(pak_path, "rb"); if (!f) return;
    unsigned char h[12]; Uint32 n = 0, ib = 0;
    fseek(f, 0, SEEK_END); long fsz = ftell(f); fseek(f, 0, SEEK_SET);
    if (fread(h, 1, 12, f) != 12 || memcmp(h, "C9PK", 4)) goto bad;
    memcpy(&n, h + 4, 4); memcpy(&ib, h + 8, 4);
    if (n < 1 || n > 65536 || ib < n * 9 || ib > (Uint32)(fsz - 12)) goto bad;
    if (!(pak = calloc(n, sizeof *pak)) || !(pak_index = malloc(ib)) || fread(pak_index, 1, ib, f) != ib) goto bad;
    char *q = pak_index, *end = pak_index + ib;
    for (Uint32 i = 0; i < n; i++) {
        if (end - q < 9) goto bad;
        memcpy(&pak[i].off, q, 4); memcpy(&pak[i].size, q + 4, 4); q += 8;
        char *z = memchr(q, 0, (size_t)(end - q));
        if (!z || z == q || pak[i].off < 12 + ib || pak[i].off > (Uint32)fsz || pak[i].size > (Uint32)fsz - pak[i].off) goto bad;
        pak[i].name = q; q = z + 1;
        if (i && strcmp(pak[i - 1].name, pak[i].name) >= 0) goto bad; /* must be sorted for bsearch */
    }
    npak = (int)n; pak_f = f;
    logf_("data.pak: %d files\n", npak);
    return;
bad:
    logf_("data.pak is damaged: using loose files (reinstall the game files if scenes are missing)\n");
    fclose(f); free(pak); free(pak_index); pak = NULL; pak_index = NULL;
}
static const PakEnt *pak_find(const char *path) {
    size_t n = strlen(g_assets);
    if (!npak || strncmp(path, g_assets, n) || path[n] != '/') return NULL;
    PakEnt key = { path + n + 1, 0, 0 };
    return bsearch(&key, pak, (size_t)npak, sizeof *pak, pak_cmp);
}
static int pak_read(const PakEnt *e, unsigned char *b) {
    SDL_LockMutex(pak_mx); /* the preload thread reads too */
    int ok = 0;
    for (int tries = 0; tries < 2 && !ok; tries++) {
        if (!pak_f || tries) { /* closed for sleep, or a stale handle: reopen */
            if (pak_f) fclose(pak_f);
            pak_f = fopen(pak_path, "rb");
        }
        ok = pak_f && fseek(pak_f, (long)e->off, SEEK_SET) == 0 && fread(b, 1, e->size, pak_f) == e->size;
    }
    SDL_UnlockMutex(pak_mx);
    return ok;
}
static void pak_close(void) { /* before sleep: no open handle on the card */
    SDL_LockMutex(pak_mx);
    if (pak_f) { fclose(pak_f); pak_f = NULL; }
    SDL_UnlockMutex(pak_mx);
}
/* a whole file, from the pack or the folder, in a malloc'd buffer with a NUL after it (*n excludes it).
 * NULL on failure; *missing tells "no such file" from "could not read it". */
static unsigned char *vf_load(const char *path, size_t *n, int *missing) {
    unsigned char *b = NULL; *n = 0; *missing = 0;
    const PakEnt *e = pak_find(path);
    if (e) {
        if (!(b = malloc((size_t)e->size + 1))) return NULL;
        if (!pak_read(e, b)) { free(b); return NULL; }
        b[e->size] = 0; *n = e->size; return b;
    }
    FILE *f = fopen(path, "rb"); if (!f) { *missing = 1; return NULL; }
    long sz = -1;
    if (fseek(f, 0, SEEK_END) == 0) sz = ftell(f);
    if (sz >= 0 && fseek(f, 0, SEEK_SET) == 0 && (b = malloc((size_t)sz + 1)) && fread(b, 1, (size_t)sz, f) == (size_t)sz) {
        b[sz] = 0; *n = (size_t)sz;
    } else { free(b); b = NULL; }
    fclose(f);
    return b;
}
static int vf_exists(const char *path) { return pak_find(path) || file_exists(path); }
/* text files from vf_load, read line by line like fgets */
typedef struct { char *buf, *p; } VText;
static int vt_open(VText *t, const char *path) {
    size_t n; int miss; t->buf = (char *)vf_load(path, &n, &miss); t->p = t->buf; return t->buf ? 0 : -1;
}
static char *vt_gets(char *line, int cap, VText *t) {
    if (!t->p || !*t->p || cap < 2) return NULL;
    const char *nl = strchr(t->p, '\n');
    size_t k = nl ? (size_t)(nl + 1 - t->p) : strlen(t->p);
    if (k > (size_t)cap - 1) k = (size_t)cap - 1;
    memcpy(line, t->p, k); line[k] = 0; t->p += k;
    return line;
}
static void vt_rewind(VText *t) { t->p = t->buf; }
static void vt_close(VText *t) { free(t->buf); t->buf = t->p = NULL; }

/* ================================================================ input */
enum { B_UP, B_DOWN, B_LEFT, B_RIGHT, B_OK, B_BACK, B_START, B_SELECT, B_L, B_R, B_TRI, NB };
static int pressed[NB], held[NB], quit_req, script_held[NB];
static double held_since[NB], repeat_at[NB];
static int repeated[NB]; /* this press is the auto-repeat of a button being held */
static void script_step(void);
static int ok_circle; /* the console is set to confirm with circle and cancel with cross (Japanese models): so do we, and the prompts say so */

#ifdef __PSP__
/* The analog stick doubles as the D-pad (menus, option sliders): one direction at a time, the one it leans to most. It has
 * to go further to start a direction than to keep it: held near a single limit it flickered, and one push moved twice */
static int stick_dir(int x, int y) {
    static int dir = -1;
    int c[4] = {128 - y, y - 128, 128 - x, x - 128}, best = 0; /* up, down, left, right as B_UP.. */
    for (int i = 1; i < 4; i++) if (c[i] > c[best]) best = i;
    if (dir >= 0 && c[dir] > 56 && c[best] <= c[dir] + 24) return dir;
    return dir = c[best] > 88 ? best : -1;
}
#endif
/* a list of n entries, `sel` chosen: the entry after this frame's presses. A new press goes round from one end to the
 * other, a held button stops there */
static int menu_step(int sel, int n, int prev, int next) {
    if (pressed[prev]) return sel > 0 ? sel - 1 : repeated[prev] ? sel : n - 1;
    if (pressed[next]) return sel < n - 1 ? sel + 1 : repeated[next] ? sel : 0;
    return sel;
}
static void input_poll(void) {
    int cur[NB] = {0};
    SDL_Event e;
    while (SDL_PollEvent(&e)) if (e.type == SDL_QUIT) quit_req = 1;
#ifdef __PSP__
    SceCtrlData pad;
    sceCtrlPeekBufferPositive(&pad, 1);
    /* a tap shorter than a slow frame (a scene starting: 0.1 to 0.2 s) was never seen: the console notes every button that
       went down since the last look. After a longer gap (sleep, a card that did not answer) old taps do not count */
    static double polled; double pt = now_s();
    SceCtrlLatch latch; unsigned b = pad.Buttons;
    if (sceCtrlReadLatch(&latch) >= 0 && pt - polled < 0.4) b |= latch.uiMake;
    polled = pt;
    cur[B_UP] = !!(b & PSP_CTRL_UP); cur[B_DOWN] = !!(b & PSP_CTRL_DOWN);
    cur[B_LEFT] = !!(b & PSP_CTRL_LEFT); cur[B_RIGHT] = !!(b & PSP_CTRL_RIGHT);
    cur[B_OK] = !!(b & (ok_circle ? PSP_CTRL_CIRCLE : PSP_CTRL_CROSS)); cur[B_BACK] = !!(b & (ok_circle ? PSP_CTRL_CROSS : PSP_CTRL_CIRCLE));
    cur[B_START] = !!(b & PSP_CTRL_START); cur[B_SELECT] = !!(b & PSP_CTRL_SELECT);
    cur[B_L] = !!(b & PSP_CTRL_LTRIGGER); cur[B_R] = !!(b & PSP_CTRL_RTRIGGER); cur[B_TRI] = !!(b & PSP_CTRL_TRIANGLE);
    int sd = stick_dir(pad.Lx, pad.Ly); if (sd >= 0) cur[B_UP + sd] = 1;
#else
    const Uint8 *k = SDL_GetKeyboardState(NULL);
    cur[B_UP] = k[SDL_SCANCODE_UP]; cur[B_DOWN] = k[SDL_SCANCODE_DOWN];
    cur[B_LEFT] = k[SDL_SCANCODE_LEFT]; cur[B_RIGHT] = k[SDL_SCANCODE_RIGHT];
    cur[B_OK] = k[SDL_SCANCODE_RETURN] || k[SDL_SCANCODE_SPACE] || k[SDL_SCANCODE_X];
    cur[B_BACK] = k[SDL_SCANCODE_BACKSPACE] || k[SDL_SCANCODE_Z];
    cur[B_START] = k[SDL_SCANCODE_ESCAPE]; cur[B_SELECT] = k[SDL_SCANCODE_TAB];
    cur[B_L] = k[SDL_SCANCODE_Q]; cur[B_R] = k[SDL_SCANCODE_W]; cur[B_TRI] = k[SDL_SCANCODE_C];
#endif
    double t = now_s();
    for (int i = 0; i < NB; i++) {
        pressed[i] = cur[i] && !held[i]; repeated[i] = 0;
        if (pressed[i]) { held_since[i] = t; repeat_at[i] = t + 0.35; }
        /* auto-repeat for directions */
        if (cur[i] && held[i] && i <= B_RIGHT && t >= repeat_at[i]) { pressed[i] = repeated[i] = 1; repeat_at[i] = t + 0.09; }
        held[i] = cur[i];
    }
    script_step();
    for (int i = 0; i < NB; i++) held[i] |= script_held[i];
}

/* ---- scripted input for automated UI tests (file "inputscript.txt"; desktop: --script FILE)
 *   wait <seconds> | press <OK|BACK|START|SELECT|UP|DOWN|LEFT|RIGHT|L|R> | shot <name> | log <text> | quit */
static FILE *script_f;
static double script_wait_until;
static char script_shot[64];
static const char *BN[NB] = {"UP", "DOWN", "LEFT", "RIGHT", "OK", "BACK", "START", "SELECT", "L", "R", "TRI"};
static void logf_(const char *fmt, ...);
static void script_step(void) {
    if (!script_f) return;
    double t = SDL_GetPerformanceCounter() / (double)SDL_GetPerformanceFrequency();
    if (t < script_wait_until) return;
    char line[128];
    while (fgets(line, sizeof line, script_f)) {
        char cmd[16], arg[64] = "";
        if (sscanf(line, "%15s %63s", cmd, arg) < 1 || cmd[0] == '#') continue;
        if (!strcmp(cmd, "wait")) { script_wait_until = t + atof(arg); return; }
        if (!strcmp(cmd, "press")) { for (int i = 0; i < NB; i++) if (!strcmp(arg, BN[i])) pressed[i] = 1; script_wait_until = t + 0.05; return; }
        if (!strcmp(cmd, "hold") || !strcmp(cmd, "release")) { for (int i = 0; i < NB; i++) if (!strcmp(arg, BN[i])) script_held[i] = cmd[0] == 'h'; continue; }
        if (!strcmp(cmd, "shot")) { snprintf(script_shot, sizeof script_shot, "%s", arg); return; }
        if (!strcmp(cmd, "log")) { logf_("SCRIPT state %d sel %d: %s", script_state(), script_sel(), line + 4); continue; }
        if (!strcmp(cmd, "quit")) { quit_req = 1; return; }
#ifdef __PSP__
        if (!strcmp(cmd, "sleep")) { pw_resumed = 1; pw_req = 1; return; } /* test: park + resume as around PSP sleep */
#endif
    }
    fclose(script_f); script_f = NULL; memset(script_held, 0, sizeof script_held);
}

/* ================================================================ audio */
enum { S_VO, S_AMB, S_MOV, S_BGM, S_SFX, NS };
typedef struct {
    mpg123_handle *mh;
    int channels, loop, active, pending; /* pending: opened, waits for a VOSEEK to start */
    int open; void *rd;                  /* holds a file open, read through this Rd */
    float gain, target, step;            /* fades (per sample) */
    char path[256]; int reopens;          /* for reopening after a read error (file handles die across PSP sleep) */
    int rate;                             /* 44100, or 22050: upsampled 2x in stream_read */
    Sint16 prev[2], carry[2]; int has_carry; /* upsampler state: last source frame, an output frame left over */
    const Sint16 *pcm; int pcm_n, pcm_at, pcm_ch; /* a short sound played from memory instead (44100: see sfx_load) */
} Stream;

static Stream st[NS];
static volatile Sint64 clock_frames; /* scene clock, advances only while a scene plays */
static volatile Uint64 clock_at;     /* when the audio thread last moved it */
static volatile int clock_run, game_paused;
static float vol_scene = 1.0f, vol_ui = 1.0f;
static SDL_AudioDeviceID audio_dev;
static int tex_stamp; /* counts scene loads: marks what the current scene uses */

/* mpg123 reads a file as it needs it: 4 bytes of header, then one frame of 200-400 bytes, ~80 small reads a second from
 * the memory stick for each sound, on the audio thread. This reader fetches 16 KB at a time instead. */
typedef struct { int fd; off_t pos, size, bstart; int blen; unsigned char b[16384]; } Rd;
static ssize_t rd_read(void *h, void *out, size_t n) {
    Rd *r = h; size_t done = 0;
    while (done < n) {
        if (r->pos < r->bstart || r->pos >= r->bstart + r->blen) {
            if (r->pos >= r->size) break;
            r->bstart = r->pos; r->blen = 0;
            if (lseek(r->fd, r->pos, SEEK_SET) < 0) return done ? (ssize_t)done : -1;
            int got = (int)read(r->fd, r->b, sizeof r->b);
            if (got <= 0) return done ? (ssize_t)done : got; /* an error (the handle died): stream_decode reopens the file */
            r->blen = got;
        }
        size_t k = (size_t)(r->bstart + r->blen - r->pos); if (k > n - done) k = n - done;
        memcpy((char *)out + done, r->b + (r->pos - r->bstart), k);
        done += k; r->pos += (off_t)k;
    }
    return (ssize_t)done;
}
static off_t rd_seek(void *h, off_t off, int whence) {
    Rd *r = h;
    off_t p = whence == SEEK_SET ? off : whence == SEEK_CUR ? r->pos + off : r->size + off;
    return p < 0 ? -1 : (r->pos = p);
}
static int snd_files; /* sound files open now, all threads. See SND_AHEAD */
static void rd_close(void *h) { Rd *r = h; close(r->fd); free(r); __sync_sub_and_fetch(&snd_files, 1); }
static int rd_open(mpg123_handle *mh, const char *path, void **rd) {
    Rd *r = malloc(sizeof *r); if (!r) return -1;
    r->pos = r->bstart = 0; r->blen = 0;
    if ((r->fd = open(path, O_RDONLY)) < 0) { free(r); return -1; }
    __sync_add_and_fetch(&snd_files, 1);
    r->size = lseek(r->fd, 0, SEEK_END);
    if (r->size <= 0) { rd_close(r); return -1; }
    *rd = r;
    return mpg123_open_handle(mh, r) == MPG123_OK ? 0 : -1; /* from here on mpg123_close calls rd_close */
}

static int stream_open(Stream *s, const char *path, int loop) {
    int err;
    if (!s->mh) {
        if (!(s->mh = mpg123_new(NULL, &err))) { logf_("mpg123: %s\n", mpg123_plain_strerror(err)); return -1; }
        mpg123_replace_reader_handle(s->mh, rd_read, rd_seek, rd_close);
    }
    s->pcm = NULL;
    mpg123_close(s->mh); s->open = 0;
    mpg123_format_none(s->mh);
    mpg123_format(s->mh, RATE, MPG123_MONO | MPG123_STEREO, MPG123_ENC_SIGNED_16);
    mpg123_format(s->mh, RATE / 2, MPG123_MONO | MPG123_STEREO, MPG123_ENC_SIGNED_16);
    s->active = 0; s->pending = 0; s->channels = 0; /* 0 until the file is known to play: see stream_decode */
    if (rd_open(s->mh, path, &s->rd) != 0) { logf_("mpg123_open %s failed (errno %d, %d sound files open)\n", path, errno, snd_files); mpg123_close(s->mh); return -1; }
    s->open = 1;
    if (s->path != path) snprintf(s->path, sizeof s->path, "%s", path);
    s->reopens = 0;
    long rate; int enc;
    if (mpg123_getformat(s->mh, &rate, &s->channels, &enc) != MPG123_OK || s->channels < 1 || s->channels > 2 ||
        (rate != RATE && rate != RATE / 2)) {
        logf_("mp3 %s: unreadable format\n", path); mpg123_close(s->mh); s->open = 0; s->channels = 0; return -1;
    }
    s->rate = (int)rate; s->has_carry = 0; s->prev[0] = s->prev[1] = 0;
    s->loop = loop; s->active = 1; s->gain = s->target = 1; s->step = 0;
    return 0;
}

static int stream_decode(Stream *s, Sint16 *out, int frames) { /* frames at the file's own rate, stereo */
    static Sint16 tmp[4096 * 2];
    int total = 0, empty = 0;
    if (s->pcm) {
        for (; total < frames && s->pcm_at < s->pcm_n; total++, s->pcm_at++) {
            const Sint16 *p = s->pcm + s->pcm_at * s->pcm_ch;
            out[total * 2] = p[0]; out[total * 2 + 1] = p[s->pcm_ch - 1];
        }
        if (s->pcm_at >= s->pcm_n) s->active = 0;
        return total;
    }
    if (!s->channels) { s->active = 0; return 0; } /* a VOSEEK started a voice whose file is missing or damaged: below
                                                      this divided by the channel count, a crash on the PSP */
    while (total < frames && s->active) {
        if (empty > 2) { s->active = 0; break; } /* dead file (bad mp3, card gone after sleep): stop, never spin */
        int want = frames - total; if (want > 4096) want = 4096;
        size_t bytes = 0;
        int r = mpg123_read(s->mh, (unsigned char *)tmp, (size_t)want * s->channels * 2, &bytes);
        int got = (int)(bytes / (2 * s->channels));
        for (int i = 0; i < got; i++) {
            Sint16 l = tmp[i * s->channels], rr = s->channels == 2 ? tmp[i * 2 + 1] : l;
            out[(total + i) * 2] = l; out[(total + i) * 2 + 1] = rr;
        }
        total += got;
        if (r != MPG123_DONE && r != MPG123_OK && r != MPG123_NEW_FORMAT && got == 0 && s->reopens < 3) {
            /* read error, e.g. after the PSP slept: reopen the file and continue at the same sample */
            off_t pos = mpg123_tell(s->mh);
            int loop = s->loop, reopens = s->reopens + 1; float g = s->gain, tg = s->target, sp = s->step; int pend = s->pending;
            if (stream_open(s, s->path, loop) == 0) {
                if (pos > 0) mpg123_seek(s->mh, pos, SEEK_SET);
                s->gain = g; s->target = tg; s->step = sp; s->pending = pend; s->reopens = reopens;
                continue;
            }
        }
        if (got > 0) { s->reopens = 0; empty = 0; } else empty++;
        if (r == MPG123_DONE || (r != MPG123_OK && r != MPG123_NEW_FORMAT && got == 0)) {
            if (s->loop) mpg123_seek(s->mh, 0, SEEK_SET); else s->active = 0;
        }
    }
    return total;
}
/* frames at the mix rate (44.1 kHz): a 22.05 kHz file is upsampled 2x by linear interpolation */
static int stream_read(Stream *s, Sint16 *out, int frames) {
    if (s->rate != RATE / 2) return stream_decode(s, out, frames);
    static Sint16 half[4096 * 2 + 2];
    int total = 0;
    if (s->has_carry && frames > 0) { out[0] = s->carry[0]; out[1] = s->carry[1]; s->has_carry = 0; total = 1; }
    int need = (frames - total + 1) / 2; if (need > 4096) need = 4096;
    int got = need > 0 ? stream_decode(s, half, need) : 0;
    for (int i = 0; i < got; i++) {
        Sint16 l = half[i * 2], r = half[i * 2 + 1];
        out[total * 2] = (Sint16)((s->prev[0] + l) / 2); out[total * 2 + 1] = (Sint16)((s->prev[1] + r) / 2); total++;
        if (total < frames) { out[total * 2] = l; out[total * 2 + 1] = r; total++; }
        else { s->carry[0] = l; s->carry[1] = r; s->has_carry = 1; }
        s->prev[0] = l; s->prev[1] = r;
    }
    return total;
}
/* Seeking far into an mp3 reads the file up to there (2 MB for a voice line three minutes in: half a second or more on
 * the PSP, on every resume, load and wake). Our files have a constant bitrate, so the place of a frame can be worked out
 * to the byte (+-1, the encoder's rounding): look for its header there and tell mpg123. Anything unexpected: the slow way.
 * (MPG123_FUZZY is as quick, but lands over 70 ms off: the voice would run beside its text.) */
static int hdr_ok(const unsigned char *h, const unsigned char *first) { return h[0] == first[0] && h[1] == first[1] && ((h[2] ^ first[2]) & 0xfd) == 0; }
static void seek_hint(mpg123_handle *mh, int fd, off_t sample) {
    struct mpg123_frameinfo fi; off_t *have, step; size_t fill;
    if (mpg123_info(mh, &fi) != MPG123_OK || fi.layer != 3 || fi.bitrate <= 0 || fi.rate <= 0) return;
    int spf = fi.version == MPG123_1_0 ? 1152 : 576;
    off_t n = sample / spf - 12; /* some frames early: mpg123 decodes a few before the target */
    if (n < 300 || mpg123_index(mh, &have, &step, &fill) != MPG123_OK || fill < 1) return;
    off_t start = have[0], at = start + (off_t)((long long)n * (spf / 8) * 1000 * fi.bitrate / fi.rate);
    unsigned char first[4], b[8]; int off = -1;
    if (lseek(fd, start, SEEK_SET) < 0 || read(fd, first, 4) != 4 || first[0] != 0xff || (first[1] & 0xe0) != 0xe0) return;
    if (lseek(fd, at - 2, SEEK_SET) < 0 || read(fd, b, 8) != 8) return;
    for (int i = 0; i < 5; i++) if (hdr_ok(b + i, first)) { if (off >= 0) return; off = i; }
    if (off < 0) return;
    off_t idx[2] = {start, at - 2 + off};
    mpg123_set_index(mh, idx, n, 2);
}
/* to a sample of the file, quickly */
static void stream_seek_to(Stream *s, off_t pos) {
    if (!s->mh) return;
    if (s->open && s->rd && pos > mpg123_tell(s->mh)) { seek_hint(s->mh, ((Rd *)s->rd)->fd, pos); ((Rd *)s->rd)->blen = 0; } /* (every read of ours seeks first) */
    mpg123_seek(s->mh, pos, SEEK_SET);
    s->has_carry = 0;
}
/* seek to a time in seconds (the file's own sample rate) */
static void stream_seek(Stream *s, double secs) { stream_seek_to(s, (off_t)(secs * (s->rate ? s->rate : RATE))); }

#ifdef __PSP__
/* sleep: file handles on the card do not survive it. Every open music/voice/ambience file is closed at its current
 * sample before the console sleeps and reopened there after wake (retrying while the card comes back), instead of
 * waiting for a failed read: a reopen tried before the card is back stopped that sound for the rest of the scene. */
static off_t park_pos[NS]; static int park_on[NS];
static void streams_park(void) { /* the audio device is closed: no callback is running */
    for (int i = 0; i < NS; i++) {
        Stream *s = &st[i]; park_on[i] = 0;
        if (!s->open) continue; /* also one that has ended but starts again later (VOSEEK) */
        park_pos[i] = mpg123_tell(s->mh); park_on[i] = 1;
        mpg123_close(s->mh); s->open = 0;
    }
}
static int streams_unpark(void) { /* returns how many sounds came back; logs any that did not */
    int n = 0;
    for (int i = 0; i < NS; i++) {
        if (!park_on[i]) continue;
        Stream *s = &st[i]; park_on[i] = 0;
        int loop = s->loop, act = s->active, pend = s->pending; float g = s->gain, tg = s->target, sp = s->step;
        int ok = -1;
        for (int k = 0; k < 10 && (ok = stream_open(s, s->path, loop)) != 0; k++) sceKernelDelayThread(100000);
        if (ok != 0) { s->active = s->pending = 0; logf_("wake: %s did not reopen\n", s->path); continue; }
        if (park_pos[i] > 0) stream_seek_to(s, park_pos[i]);
        s->active = act; s->pending = pend; s->gain = g; s->target = tg; s->step = sp; n++;
    }
    return n;
}
#endif
static void audio_cb(void *ud, Uint8 *stream, int len);
static int audio_open(void) {
    SDL_AudioSpec want = {0}, have;
    want.freq = RATE; want.format = AUDIO_S16SYS; want.channels = 2; want.samples = 1024; want.callback = audio_cb;
    audio_dev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
    if (!audio_dev) return -1;
    SDL_PauseAudioDevice(audio_dev, 0);
    return 0;
}
static void audio_cb(void *ud, Uint8 *stream, int len) {
    (void)ud;
    Uint64 began = SDL_GetPerformanceCounter();
    static Sint16 buf[8192 * 2];
    static float mix[8192 * 2];
    memset(stream, 0, len);
    int frames = len / 4; if (frames > 8192) frames = 8192;
    memset(mix, 0, sizeof(float) * frames * 2);
    for (int s = 0; s < NS; s++) {
        Stream *x = &st[s];
        if (!x->active || x->pending) continue;
        if (game_paused && (s == S_VO || s == S_AMB || s == S_MOV)) continue;
        int n = stream_read(x, buf, frames);
        float v = (s == S_SFX) ? vol_ui : vol_scene;
        for (int i = 0; i < n; i++) {
            if (x->step != 0) {
                x->gain += x->step;
                if ((x->step > 0 && x->gain >= x->target) || (x->step < 0 && x->gain <= x->target)) {
                    x->gain = x->target; x->step = 0;
                    if (x->gain <= 0) { x->active = 0; break; }
                }
            }
            float g = v * x->gain;
            mix[i * 2] += buf[i * 2] * g; mix[i * 2 + 1] += buf[i * 2 + 1] * g;
        }
    }
    Sint16 *o = (Sint16 *)stream;
    for (int i = 0; i < frames * 2; i++) { float m = mix[i]; o[i] = (Sint16)(m > 32767 ? 32767 : m < -32768 ? -32768 : m); }
    if (clock_run && !game_paused) { clock_at = began; clock_frames += frames; } /* in this order: see scene_t */
}

/* open a file on channel s, `at` seconds in. The file is opened and positioned on a spare stream first and swapped in
 * under the lock: opening one on the memory stick inside the lock held up the audio thread, whose buffers cover only
 * ~46 ms, so the music could crackle at every menu sound. Main thread only. */
static Stream spare;
static void snd_swap(int s) {
    SDL_LockAudioDevice(audio_dev);
    Stream old = st[s]; st[s] = spare; spare = old;
    SDL_UnlockAudioDevice(audio_dev);
    if (spare.mh) mpg123_close(spare.mh); /* no file handle left open: they do not survive sleep */
    spare.active = spare.pending = spare.open = 0;
}
/* close the files of sounds that have ended (main thread, every frame). They stayed open until the channel was used
 * again: at a choice that made 10 open files with the ones opened ahead, more than a PSP allows, and the next one (the
 * click of the choice, a voice opened ahead) failed. keep_vo: the voice ended, but a VOSEEK will start it again */
static void snd_reap(int keep_vo) {
    for (int s = 0; s < NS; s++) {
        if (!st[s].open || st[s].active || st[s].pending || (s == S_VO && keep_vo)) continue;
        SDL_LockAudioDevice(audio_dev);
        mpg123_handle *mh = st[s].mh; st[s].mh = spare.mh; st[s].open = 0; spare.mh = mh; /* spare's is always closed */
        SDL_UnlockAudioDevice(audio_dev);
        mpg123_close(mh);
    }
}
static int prep_take(const char *path);
static void prep_drop(int all);
static int snd_open(int s, const char *path, int loop, float fadein, double at, int pending) {
    int ok = prep_take(path) || stream_open(&spare, path, loop) == 0;
    if (!ok && file_exists(path)) { prep_drop(1); ok = stream_open(&spare, path, loop) == 0; } /* it is there: too many open files? */
    if (ok) {
        spare.loop = loop;
        if (at > 0.01) stream_seek(&spare, at);
        if (fadein > 0) { spare.gain = 0; spare.target = 1; spare.step = 1.0f / (fadein * RATE); }
        spare.pending = pending;
    } else spare.active = spare.pending = 0;
    snd_swap(s);
    return ok ? 0 : -1;
}
static void snd_play(int s, const char *rel, int loop, float fadein) {
    char p[512]; asset_path(p, sizeof p, rel);
    snd_open(s, p, loop, fadein, 0, 0);
}
static void snd_stop(int s, float fadeout) {
    SDL_LockAudioDevice(audio_dev);
    if (fadeout > 0 && st[s].active && st[s].gain > 0) { st[s].target = 0; st[s].step = -st[s].gain / (fadeout * RATE); }
    else { st[s].active = 0; st[s].pending = 0; }
    SDL_UnlockAudioDevice(audio_dev);
}
/* the sounds of menus and choices, decoded into memory by the background thread (under 1 MB together): opening an mp3
 * costs ~30 ms on the PSP, a dropped frame or two for every press, and one more open file */
static struct { const char *name; Sint16 *pcm; int ch; volatile int n; } sfxc[] =
    {{"MainMenuRollover"}, {"Phone_button"}, {"PhoneSelect"}, {"MainMenuPress"}, {"Phone_close"}};
#define NSFXC (int)(sizeof sfxc / sizeof sfxc[0])
static void sfx_load(void) {
    static Stream s;
    for (int i = 0; i < NSFXC; i++) {
        char r[128], p[512]; snprintf(r, sizeof r, "audio/%s.mp3", sfxc[i].name); asset_path(p, sizeof p, r);
        if (stream_open(&s, p, 0) != 0) continue;
        const size_t cap = (size_t)RATE * 3 * 2 * (size_t)s.channels; /* bytes: 3 s at most; anything else keeps playing from its file */
        unsigned char *b = s.rate == RATE ? malloc(cap) : NULL;
        size_t got = 0;
        while (b && got < cap) {
            size_t k = 0; int e = mpg123_read(s.mh, b + got, cap - got, &k);
            got += k; if (e != MPG123_OK || !k) break;
        }
        if (b && got && got < cap) {
            Sint16 *o = (Sint16 *)b; int n = (int)(got / 2) / s.channels, ch = s.channels;
            if (ch == 2) { /* both sides the same: half the memory */
                int same = 1; for (int k = 0; k < n && same; k++) same = o[k * 2] == o[k * 2 + 1];
                if (same) { for (int k = 0; k < n; k++) o[k] = o[k * 2]; ch = 1; }
            }
            void *fit = realloc(b, (size_t)n * (size_t)ch * 2);
            sfxc[i].pcm = fit ? fit : (void *)b; sfxc[i].ch = ch; __sync_synchronize(); sfxc[i].n = n;
        } else free(b);
        mpg123_close(s.mh); s.open = 0;
    }
    if (s.mh) { mpg123_delete(s.mh); s.mh = NULL; }
}
static void sfx(const char *name) {
    for (int i = 0; i < NSFXC; i++) if (sfxc[i].n && !strcmp(sfxc[i].name, name)) {
        spare.pcm = sfxc[i].pcm; spare.pcm_n = sfxc[i].n; spare.pcm_ch = sfxc[i].ch; spare.pcm_at = 0; spare.rate = RATE; spare.has_carry = 0;
        spare.loop = 0; spare.gain = spare.target = 1; spare.step = 0; spare.pending = 0; spare.active = 1;
        snd_swap(S_SFX);
        return;
    }
    char r[128]; snprintf(r, sizeof r, "audio/%s.mp3", name); snd_play(S_SFX, r, 0, 0);
}

/* ================================================================ textures */
static SDL_Renderer *ren;
static Uint32 fmt565 = SDL_PIXELFORMAT_RGB565;

typedef struct { char path[128]; SDL_Texture *tex; int tw, th, bytes, stamp, keep, opaque, gui; } TexEnt; /* gui: 1 + its index there */
#define MAXTEX 192
static TexEnt texc[MAXTEX];
static long tex_bytes_total, tex_bytes_peak;

static int p2(int n) { int v = 1; while (v < n) v <<= 1; return v; }

static SDL_Texture *tex_create(const unsigned char *px, int w, int h, int *bytes) {
    /* opaque -> 565 (half the memory, faster to draw) */
    int opaque = 1;
    for (int i = 3; i < w * h * 4; i += 4) if (px[i] != 255) { opaque = 0; break; }
    SDL_Texture *t;
    if (opaque) {
        t = SDL_CreateTexture(ren, fmt565, SDL_TEXTUREACCESS_STATIC, w, h);
        Uint16 *c = malloc((size_t)w * h * 2);
        if (!c) die("out of memory converting a %dx%d image\n", w, h);
        int bgr = fmt565 == SDL_PIXELFORMAT_BGR565;
        for (int i = 0; i < w * h; i++) {
            int r = px[i * 4], g = px[i * 4 + 1], b = px[i * 4 + 2];
            c[i] = bgr ? (Uint16)(((b >> 3) << 11) | ((g >> 2) << 5) | (r >> 3)) : (Uint16)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
        }
        SDL_UpdateTexture(t, NULL, c, w * 2);
        free(c);
        *bytes = p2(w) * p2(h) * 2;
    } else {
        t = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STATIC, w, h);
        SDL_UpdateTexture(t, NULL, px, w * 4);
        *bytes = p2(w) * p2(h) * 4;
    }
    if (!t) {
#ifdef __PSP__
        struct mallinfo mi = mallinfo();
        die("texture %dx%d: %s (textures %ld KB, heap in use %d KB, max free block %d KB)\n", w, h, SDL_GetError(),
            tex_bytes_total / 1024, mi.uordblks / 1024, (int)(sceKernelMaxFreeMemSize() / 1024));
#else
        die("texture %dx%d: %s\n", w, h, SDL_GetError());
#endif
    }
    SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
    return t;
}

static double t_decode, t_upload;
static int pf_hits; /* images a scene load took from the preloader */
#include <lz4frame.h>
/* ---- background work: a low-priority thread reads + unpacks the next scene's .c9t files (file read and LZ4
 * were ~all of a 0.3-0.9 s scene load on the PSP) and its .tl timeline; c9t_load then only uploads. What is held here
 * is capped (pf_cap, by how much memory is free: see preload_scene). The same thread writes the automatic saves. */
#define NPF 64
typedef struct { char path[224]; unsigned char *raw; size_t rawn; int w, h, fmt, st, drop; } Pf; /* st 0 free 1 queued 2 busy 3 ready 4 failed; fmt -1: text */
static Pf pf[NPF];
static SDL_mutex *pf_mx; static SDL_sem *pf_sem; static size_t pf_bytes, pf_cap = 3 << 20; static volatile int pf_quit, pf_pause, pf_busy;
/* saves written by that thread, one waiting copy per file (a newer one replaces it): writing one takes two syncs of
 * the memory stick, which stalled the picture every 30 s and at every scene start */
static struct { const char *path; char data[2048]; int len; } sjob[2] = {{"persist.txt"}, {"saves/slot0.txt"}};
static int pf_alive; static volatile int sj_busy, save_bad; /* save_bad: the last automatic save could not be written (card full, locked or gone) */
/* sound files opened ahead by that thread (the next scene's voice and ambience, a movie's sound): ~30 ms each */
#define SND_AHEAD 3 /* open nothing ahead while this many sound files are open: with data.pak, a video, a save being written
                      and the sound started next that makes 7 files, and a real PSP has room for about 8 */
static struct { char path[256]; Stream s; int st, stamp, seq; } prep[6]; static int prep_seq; /* st as in Pf; stamp: tex_stamp when asked for */
static int file_put(const char *path, const char *data, int len);
static int is_tl(const char *p) { size_t n = strlen(p); return n > 3 && !strcmp(p + n - 3, ".tl"); }
static int pf_read(const char *p, unsigned char **raw, size_t *rawn, int *w, int *h, int *fmt) {
    size_t sz; int miss;
    unsigned char *z = vf_load(p, &sz, &miss);
    if (!z) return miss ? -2 : -1; /* -2: no such file, -1: damaged or no memory */
    if (sz < 16 || memcmp(z, "C9T1", 4)) { free(z); return -1; }
    Uint32 hd[3]; memcpy(hd, z + 4, 12);
    *w = hd[0]; *h = hd[1]; *fmt = hd[2];
    if (hd[0] < 1 || hd[0] > 1024 || hd[1] < 1 || hd[1] > 1024 || hd[2] > 1) { free(z); return -1; } /* damaged file */
    *rawn = (size_t)*w * *h * (*fmt ? 4 : 2);
    *raw = malloc(*rawn);
    LZ4F_dctx *dc = NULL;
    if (LZ4F_isError(LZ4F_createDecompressionContext(&dc, LZ4F_VERSION))) { free(*raw); *raw = NULL; free(z); return -1; } /* no memory */
    size_t dstn = *rawn, srcn = sz - 16;
    size_t r = *raw ? LZ4F_decompress(dc, *raw, &dstn, z + 16, &srcn, NULL) : 1;
    LZ4F_freeDecompressionContext(dc); free(z);
    if (!*raw || LZ4F_isError(r) || dstn != *rawn) { free(*raw); *raw = NULL; return -1; }
    return 0;
}
static int pf_worker(void *ud) {
    (void)ud;
    SDL_SetThreadPriority(SDL_THREAD_PRIORITY_LOW);
    sfx_load();
    while (!pf_quit) {
        SDL_SemWait(pf_sem);
        for (;;) {
            SDL_LockMutex(pf_mx);
            Pf *e = NULL;
            int sj = -1; static char sd[sizeof sjob[0].data]; int sn = 0;
            if (!pf_pause) for (int i = 0; i < 2 && sj < 0; i++) if (sjob[i].len) sj = i;
            if (sj >= 0) { sn = sjob[sj].len; memcpy(sd, sjob[sj].data, (size_t)sn); sjob[sj].len = 0; sj_busy = 1; }
            if (sj >= 0) { SDL_UnlockMutex(pf_mx); save_bad = file_put(sjob[sj].path, sd, sn) < 0; sj_busy = 0; continue; }
            int pr = -1;
            if (!pf_pause && __sync_fetch_and_add(&snd_files, 0) < SND_AHEAD) for (int i = 0; i < 6; i++) if (prep[i].st == 1 && (pr < 0 || prep[i].seq < prep[pr].seq)) pr = i; /* in the order asked for */
            if (pr >= 0) {
                prep[pr].st = 2; pf_busy = 1; SDL_UnlockMutex(pf_mx);
                int ok = stream_open(&prep[pr].s, prep[pr].path, 0) == 0;
                SDL_LockMutex(pf_mx); prep[pr].st = ok ? 3 : 0; pf_busy = 0; SDL_UnlockMutex(pf_mx); continue;
            }
            if (log_late && !pf_pause) { pf_busy = 1; SDL_UnlockMutex(pf_mx); log_flush(); pf_busy = 0; continue; }
            if (!pf_pause) for (int i = 0; i < NPF; i++) if (pf[i].st == 1) { e = &pf[i]; break; }
            if (e && pf_bytes >= pf_cap) { e->st = 4; SDL_UnlockMutex(pf_mx); continue; } /* over the cap: leave it to the load */
            if (e) { e->st = 2; e->drop = 0; pf_busy = 1; }
            SDL_UnlockMutex(pf_mx);
            if (!e || pf_quit) break;
            unsigned char *raw = NULL; size_t rawn = 0; int w = 0, h = 0, fmt = -1, ok;
            if (is_tl(e->path)) { int miss; ok = (raw = vf_load(e->path, &rawn, &miss)) != NULL; }
            else ok = pf_read(e->path, &raw, &rawn, &w, &h, &fmt) == 0;
            SDL_LockMutex(pf_mx);
            if (ok && e->drop) { free(raw); e->st = 0; } /* cleared while it was being read */
            else if (ok) { e->raw = raw; e->rawn = rawn; e->w = w; e->h = h; e->fmt = fmt; e->st = 3; pf_bytes += rawn; }
            else e->st = 4;
            pf_busy = 0;
            SDL_UnlockMutex(pf_mx);
        }
    }
    return 0;
}
static void pf_init(void) {
    pf_mx = SDL_CreateMutex(); pf_sem = SDL_CreateSemaphore(0);
    SDL_Thread *th = SDL_CreateThread(pf_worker, "preload", NULL);
    if (th) { SDL_DetachThread(th); pf_alive = 1; }
}
/* ask for a sound file to be opened ahead (main thread) */
static void snd_prep(const char *path) {
    if (!pf_alive || strlen(path) >= sizeof prep[0].path) return;
    SDL_LockMutex(pf_mx);
    int fr = -1, have = 0;
    for (int i = 0; i < 6; i++) { if (!prep[i].st) fr = i; else if (!strcmp(prep[i].path, path)) { have = 1; prep[i].stamp = tex_stamp; } }
    if (!have && fr >= 0) { strcpy(prep[fr].path, path); prep[fr].stamp = tex_stamp; prep[fr].seq = ++prep_seq; prep[fr].st = 1; SDL_SemPost(pf_sem); }
    SDL_UnlockMutex(pf_mx);
}
/* move a file opened ahead into `spare`; 0 if there is none (or it has not been started: opened by the caller) */
static int prep_take(const char *path) {
    if (!pf_alive) return 0;
    for (;;) {
        int got = 0, busy = 0;
        SDL_LockMutex(pf_mx);
        for (int i = 0; i < 6; i++) if (prep[i].st && !strcmp(prep[i].path, path)) {
            if ((busy = prep[i].st == 2)) break;
            if (prep[i].st == 3) { Stream t = prep[i].s; prep[i].s = spare; spare = t; got = 1; }
            prep[i].st = 0; break;
        }
        SDL_UnlockMutex(pf_mx);
        if (!busy) return got;
        SDL_Delay(2);
    }
}
/* close what was opened ahead and not used: all of it (sleep: no file may stay open), or what older scenes asked for */
static void prep_drop(int all) {
    if (!pf_alive) return;
    for (int i = 0; i < 6; i++) for (;;) {
        SDL_LockMutex(pf_mx);
        int busy = prep[i].st == 2, go = prep[i].st && (all || prep[i].stamp != tex_stamp);
        if (go && prep[i].st == 3) { mpg123_close(prep[i].s.mh); prep[i].s.open = 0; }
        if (go && !busy) prep[i].st = 0;
        SDL_UnlockMutex(pf_mx);
        if (!go || !busy) break;
        SDL_Delay(2);
    }
    SDL_SemPost(pf_sem); /* there may be room now for one that is still waiting */
}
/* hand a save to the thread (main thread). 0 if it cannot take it: write it here */
static int save_later(const char *path, const char *data, int len) {
    if (!pf_alive || len < 1 || len > (int)sizeof sjob[0].data) return 0;
    for (int i = 0; i < 2; i++) if (!strcmp(sjob[i].path, path)) {
        SDL_LockMutex(pf_mx);
        memcpy(sjob[i].data, data, (size_t)len); sjob[i].len = len;
        SDL_UnlockMutex(pf_mx);
        SDL_SemPost(pf_sem);
        return 1;
    }
    return 0;
}
/* before sleep, exit, or writing one of those files here: everything handed over is on the card (10 s at most) */
static void save_wait(void) {
    for (int i = 0; pf_alive && i < 5000; i++) {
        SDL_LockMutex(pf_mx); int left = sjob[0].len || sjob[1].len || sj_busy; SDL_UnlockMutex(pf_mx);
        if (!left) return;
        SDL_Delay(2);
    }
}
/* queue a .c9t or .tl path (main thread) */
static void pf_queue(const char *c9t) {
    if (!pf_mx) return;
    SDL_LockMutex(pf_mx);
    int ok = pf_bytes < pf_cap && strlen(c9t) < sizeof pf[0].path;
    Pf *fr = NULL;
    for (int i = 0; i < NPF && ok; i++) {
        if (pf[i].st && !strcmp(pf[i].path, c9t)) ok = 0;
        if (!pf[i].st && !fr) fr = &pf[i];
    }
    if (ok && fr) { snprintf(fr->path, sizeof fr->path, "%s", c9t); fr->st = 1; SDL_SemPost(pf_sem); }
    SDL_UnlockMutex(pf_mx);
}
/* take a preloaded image (waits if it is being read right now); 0 if not preloaded */
static int pf_take(const char *c9t, unsigned char **raw, size_t *rawn, int *w, int *h, int *fmt) {
    if (!pf_mx) return 0;
    for (;;) {
        SDL_LockMutex(pf_mx);
        Pf *e = NULL;
        for (int i = 0; i < NPF; i++) if (pf[i].st && !strcmp(pf[i].path, c9t)) { e = &pf[i]; break; }
        if (!e || e->st == 1 || e->st == 4) { if (e) { e->st = 0; } SDL_UnlockMutex(pf_mx); return 0; } /* not started: read it here */
        if (e->st == 3) {
            *raw = e->raw; *rawn = e->rawn; *w = e->w; *h = e->h; *fmt = e->fmt;
            pf_bytes -= e->rawn; e->raw = NULL; e->st = 0;
            SDL_UnlockMutex(pf_mx); return 1;
        }
        SDL_UnlockMutex(pf_mx);
        SDL_Delay(2); /* busy: being read */
    }
}
/* drop whatever the new scene did not use (main thread, after a scene load) */
static void pf_clear(void) {
    if (!pf_mx) return;
    SDL_LockMutex(pf_mx);
    for (int i = 0; i < NPF; i++) if (pf[i].st == 2) pf[i].drop = 1;
    for (int i = 0; i < NPF; i++) if (pf[i].st == 1 || pf[i].st == 3 || pf[i].st == 4) {
        if (pf[i].st == 3) { pf_bytes -= pf[i].rawn; free(pf[i].raw); pf[i].raw = NULL; }
        pf[i].st = 0;
    }
    SDL_UnlockMutex(pf_mx);
}

/* a queued file that is ready, still owned by the preloader (only this thread takes or frees one); *wait: not read yet */
static const char *pf_peek(const char *path, int *wait) {
    const char *t = NULL; *wait = 0;
    if (!pf_mx) return NULL;
    SDL_LockMutex(pf_mx);
    for (int i = 0; i < NPF; i++) if (pf[i].st && !strcmp(pf[i].path, path)) {
        if (pf[i].st == 3) t = (const char *)pf[i].raw;
        *wait = pf[i].st == 1 || pf[i].st == 2;
        break;
    }
    SDL_UnlockMutex(pf_mx);
    return t;
}
static void tex_trim(long budget);
/* out of memory while loading: give back everything that is only kept to save time */
static void mem_squeeze(void) { logf_("low memory: dropping cached images%s\n", heap_note()); pf_clear(); tex_trim(0); }

/* .c9t: pre-decoded pixels (tools/assets.py conv_c9t). Returns texture or NULL if no .c9t next to the png. */
static SDL_Texture *c9t_load(const char *png, int *w, int *h, int *bytes) {
    char p[520]; size_t n = strlen(png);
    if (n < 4 || n + 1 > sizeof p) return NULL;
    memcpy(p, png, n - 3); strcpy(p + n - 3, "c9t");
    unsigned char *raw; size_t rawn; int fmt;
    if (pf_take(p, &raw, &rawn, w, h, &fmt)) pf_hits++;
    else {
        int r = pf_read(p, &raw, &rawn, w, h, &fmt); /* one open per image: opening files is slow on the card */
        if (r == -2) return NULL;
        if (r != 0) { mem_squeeze(); r = pf_read(p, &raw, &rawn, w, h, &fmt); }
        if (r != 0) { logf_("c9t %s: bad data\n", p); return NULL; }
    }
    double t0 = now_s();
    SDL_Texture *t;
    if (fmt == 0) {
        if (fmt565 != SDL_PIXELFORMAT_BGR565) { /* desktop: swap to RGB565 */
            Uint16 *c = (Uint16 *)raw;
            for (size_t i = 0; i < rawn / 2; i++) c[i] = (Uint16)((c[i] >> 11) | (c[i] & 0x07E0) | (c[i] << 11));
        }
        if (!(t = SDL_CreateTexture(ren, fmt565, SDL_TEXTUREACCESS_STATIC, *w, *h))) { mem_squeeze(); t = SDL_CreateTexture(ren, fmt565, SDL_TEXTUREACCESS_STATIC, *w, *h); }
        if (t) SDL_UpdateTexture(t, NULL, raw, *w * 2);
        *bytes = p2(*w) * p2(*h) * 2;
    } else {
        if (!(t = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STATIC, *w, *h))) { mem_squeeze(); t = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STATIC, *w, *h); }
        if (t) SDL_UpdateTexture(t, NULL, raw, *w * 4);
        *bytes = p2(*w) * p2(*h) * 4;
    }
    if (t) SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
    t_upload += now_s() - t0;
    free(raw);
    if (!t) die("texture %dx%d: %s\n", *w, *h, SDL_GetError());
    return t;
}
/* load (or reuse) a texture; path is the full file path */
static void tex_free(TexEnt *e) { if (e && e->tex) { SDL_DestroyTexture(e->tex); tex_bytes_total -= e->bytes; e->tex = NULL; } }
static int tex_opaque(SDL_Texture *t) { Uint32 f = 0; SDL_QueryTexture(t, &f, NULL, NULL, NULL); return f == fmt565; }
static TexEnt *tex_get(const char *path) {
    TexEnt *freeslot = NULL;
    for (int i = 0; i < MAXTEX; i++) {
        if (texc[i].tex && !strcmp(texc[i].path, path)) { texc[i].stamp = tex_stamp; return &texc[i]; }
        if (!texc[i].tex && !freeslot) freeslot = &texc[i];
    }
    if (!freeslot) { /* many small images fit the byte budget: reuse the slot unused for longest */
        for (int i = 0; i < MAXTEX; i++) if (!texc[i].keep && texc[i].stamp != tex_stamp && (!freeslot || texc[i].stamp < freeslot->stamp)) freeslot = &texc[i];
        if (!freeslot) die("texture cache full\n");
        tex_free(freeslot);
    }
    int w, h, n;
    double td0 = now_s();
    {
        int bytes; SDL_Texture *t = c9t_load(path, &w, &h, &bytes);
        if (t) {
            TexEnt *e = freeslot;
            snprintf(e->path, sizeof e->path, "%s", path);
            e->tex = t; e->bytes = bytes; e->tw = w; e->th = h; e->stamp = tex_stamp; e->keep = e->gui = 0; e->opaque = tex_opaque(t);
            tex_bytes_total += e->bytes;
            if (tex_bytes_total > tex_bytes_peak) tex_bytes_peak = tex_bytes_total;
            t_decode += now_s() - td0;
            return e;
        }
    }
    unsigned char *px = stbi_load(path, &w, &h, &n, 4);
    t_decode += now_s() - td0;
    if (!px) { logf_("image %s: %s\n", path, stbi_failure_reason()); return NULL; }
    TexEnt *e = freeslot;
    snprintf(e->path, sizeof e->path, "%s", path);
    td0 = now_s();
    e->tex = tex_create(px, w, h, &e->bytes);
    t_upload += now_s() - td0;
    e->tw = w; e->th = h; e->stamp = tex_stamp; e->keep = e->gui = 0; e->opaque = tex_opaque(e->tex);
    stbi_image_free(px);
    tex_bytes_total += e->bytes;
    if (tex_bytes_total > tex_bytes_peak) tex_bytes_peak = tex_bytes_total;
    return e;
}

/* free least-recently-used textures not used by the current scene until the rest fits the budget */
static void tex_trim(long budget) {
    for (;;) {
        long other = 0; TexEnt *old = NULL;
        for (int i = 0; i < MAXTEX; i++) {
            TexEnt *e = &texc[i];
            if (!e->tex || e->keep || e->stamp == tex_stamp) continue;
            other += e->bytes;
            if (!old || e->stamp < old->stamp) old = e;
        }
        if (!old || other <= budget) return;
        tex_free(old);
    }
}

/* image crop table: visible box + full size, in 480x270-scale px (tools/assets.py conv_image) */
typedef struct { char rel[96]; short x, y, w, h, fw, fh; } Crop;
static Crop *crops; static int ncrops;
static void crops_load(void) {
    char p[512]; snprintf(p, sizeof p, "%s/images/crop.txt", g_assets);
    FILE *f = fopen(p, "r"); if (!f) die("crop.txt missing\n");
    char rel[96]; int v[6];
    int cap = 0;
    while (fscanf(f, "%95s %d %d %d %d %d %d", rel, &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) == 7) {
        if (ncrops == cap) { /* grows: a fixed table silently misplaced every image past its end */
            Crop *more = realloc(crops, (cap += 256) * sizeof(Crop));
            if (!more) die("out of memory (crop.txt)\n");
            crops = more;
        }
        Crop *c = &crops[ncrops++];
        snprintf(c->rel, sizeof c->rel, "%s", rel);
        c->x = v[0]; c->y = v[1]; c->w = v[2]; c->h = v[3]; c->fw = v[4]; c->fh = v[5];
    }
    fclose(f);
}
static const Crop *crop_find(const char *rel) { for (int i = 0; i < ncrops; i++) if (!strcmp(crops[i].rel, rel)) return &crops[i]; return NULL; }

/* GUI images: cropped overlays with screen offsets (gui/gui.txt); loaded on demand, freed per screen */
typedef struct { char name[32]; int x, y, w, h; TexEnt *te; } Gui;
#define MAXGUI 96
static Gui gui[MAXGUI]; static int ngui;
static void gui_manifest(void) {
    char p[512]; snprintf(p, sizeof p, "%s/gui/gui.txt", g_assets);
    FILE *f = fopen(p, "r"); if (!f) die("gui.txt missing\n");
    while (ngui < MAXGUI && fscanf(f, "%31s %d %d %d %d", gui[ngui].name, &gui[ngui].x, &gui[ngui].y, &gui[ngui].w, &gui[ngui].h) == 5) ngui++;
    fclose(f);
}
static Gui *gui_get(const char *name) {
    for (int i = 0; i < ngui; i++) if (!strcmp(gui[i].name, name)) {
        Gui *g = &gui[i];
        /* the slot may have been freed and reused by another image: check it still holds ours */
        if (!g->te || !g->te->tex || g->te->gui != i + 1) {
            char p[512]; snprintf(p, sizeof p, "%s/gui/%s.png", g_assets, name);
            g->te = tex_get(p);
            if (g->te) { g->te->keep = 1; g->te->gui = i + 1; }
        }
        return g;
    }
    die("gui %s unknown\n", name);
    return NULL;
}
static int gui_has(const char *name) { for (int i = 0; i < ngui; i++) if (!strcmp(gui[i].name, name)) return 1; return 0; }
static void gui_release(const char *name) {
    for (int i = 0; i < ngui; i++) if (!strcmp(gui[i].name, name) && gui[i].te) {
        if (gui[i].te->tex && gui[i].te->gui == i + 1) tex_free(gui[i].te);
        gui[i].te = NULL;
    }
}
/* draw a gui image at its own offset (+dx,dy), alpha 0..1 */
static void gui_draw(const char *name, float dx, float dy, float a) {
    Gui *g = gui_get(name);
    if (!g->te) return;
    SDL_SetTextureAlphaMod(g->te->tex, (Uint8)(a * 255));
    SDL_SetTextureColorMod(g->te->tex, 255, 255, 255);
    SDL_FRect d = {g->x + dx, g->y + dy + Y_OFF, (float)g->w, (float)g->h};
    SDL_RenderCopyF(ren, g->te->tex, NULL, &d);
}

/* ================================================================ fonts */
typedef struct { short x, y, w, h, xo, yo, adv; } Glyph;
typedef struct { SDL_Texture *tex; float du, dv; Glyph g[256]; Glyph ext[32]; int extcp[32], next; int line_h, ascent; } Font;

static void font_load(Font *f, const char *name) {
    char p[512];
    snprintf(p, sizeof p, "%s/fonts/%s.png", g_assets, name);
    TexEnt *te = tex_get(p);
    if (!te) die("font %s missing\n", name);
    te->keep = 1; f->tex = te->tex;
#ifdef __PSP__
    /* SDL's PSP renderer scales a triangle's texture coordinates by the padded (power of two) size */
    f->du = 1.0f / p2(te->tw); f->dv = 1.0f / p2(te->th);
    SDL_SetTextureScaleMode(f->tex, SDL_ScaleModeNearest); /* always drawn 1:1 */
#else
    f->du = 1.0f / te->tw; f->dv = 1.0f / te->th;
#endif
    snprintf(p, sizeof p, "%s/fonts/%s.fnt", g_assets, name);
    FILE *fp = fopen(p, "r");
    if (!fp || fscanf(fp, "FONT %d %d", &f->line_h, &f->ascent) != 2) die("bad font %s\n", name);
    int cp, v[7];
    while (fscanf(fp, "%d %d %d %d %d %d %d %d", &cp, &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6]) == 8) {
        Glyph g = {v[0], v[1], v[2], v[3], v[4], v[5], v[6]};
        if (cp < 256) f->g[cp] = g;
        else if (f->next < 32) { f->extcp[f->next] = cp; f->ext[f->next++] = g; }
    }
    fclose(fp);
    if (!f->g['?'].adv) f->g['?'].adv = 4;
}
static const Glyph *glyph(const Font *f, int cp) {
    if (cp >= 0 && cp < 256 && (f->g[cp].adv || f->g[cp].w)) return &f->g[cp];
    for (int i = 0; i < f->next; i++) if (f->extcp[i] == cp) return &f->ext[i];
    return &f->g['?'];
}
static int utf8_next(const char **s) {
    const unsigned char *u = (const unsigned char *)*s;
    int cp, n;
    if (u[0] < 0x80) { *s += 1; return u[0]; }
    if ((u[0] & 0xE0) == 0xC0) { cp = u[0] & 0x1F; n = 1; }
    else if ((u[0] & 0xF0) == 0xE0) { cp = u[0] & 0x0F; n = 2; }
    else if ((u[0] & 0xF8) == 0xF0) { cp = u[0] & 0x07; n = 3; }
    else { *s += 1; return '?'; } /* stray continuation byte */
    for (int i = 1; i <= n; i++) {
        if ((u[i] & 0xC0) != 0x80) { *s += i; return '?'; } /* cut short (also stops at the NUL) */
        cp = cp << 6 | (u[i] & 0x3F);
    }
    *s += n + 1;
    return cp;
}
/* s was cut to a buffer's size: drop a character cut in half at its end */
static void utf8_trim(char *s) {
    size_t k = strlen(s), j = k;
    while (j > 0 && ((unsigned char)s[j - 1] & 0xC0) == 0x80) j--;
    if (j < 1 || (unsigned char)s[j - 1] < 0xC0) return;
    unsigned c = (unsigned char)s[j - 1];
    if (k - (j - 1) < (c >= 0xF0 ? 4u : c >= 0xE0 ? 3u : 2u)) s[j - 1] = 0;
}
static int text_w(const Font *f, const char *s, const char *end) {
    int w = 0;
    if (!end) end = s + strlen(s);
    while (s < end && *s) w += glyph(f, utf8_next(&s))->adv;
    return w;
}
/* s shortened with "..." to at most maxw pixels (whole if it fits) */
static const char *text_fit(const Font *f, const char *s, int maxw, char *out, size_t n) {
    if (text_w(f, s, NULL) <= maxw) return s;
    int w = text_w(f, "...", NULL); const char *e = s;
    for (const char *nx = s; *nx; e = nx) { int a = glyph(f, utf8_next(&nx))->adv; if (w + a > maxw) break; w += a; }
    while (e > s && (e[-1] == ' ' || e[-1] == '.')) e--;
    snprintf(out, n, "%.*s...", (int)(e - s), s);
    return out;
}
/* Letters are collected and drawn as one list of triangles: SDL's PSP renderer makes a separate draw call (with a
 * system call) for every SDL_RenderCopy, up to ~700 a frame for an outlined caption. While tb_hold is set, text of one
 * font and colour keeps collecting across text_draw calls; nothing else may be drawn in between. */
#define TB_MAX 256
static SDL_Vertex tb_v[TB_MAX * 4]; static int tb_i[TB_MAX * 6], tb_n, tb_hold; static const Font *tb_f; static SDL_Color tb_c;
static void text_flush(void) {
    if (!tb_n) return;
    if (!tb_i[1]) for (int i = 0; i < TB_MAX; i++) {
        static const int q[6] = {0, 1, 2, 2, 1, 3};
        for (int k = 0; k < 6; k++) tb_i[i * 6 + k] = i * 4 + q[k];
    }
    SDL_RenderGeometry(ren, tb_f->tex, tb_v, tb_n * 4, tb_i, tb_n * 6);
    tb_n = 0;
}
static void text_draw(const Font *f, int x, int y, const char *s, const char *end, SDL_Color c, Uint8 a) {
    if (!end) end = s + strlen(s);
    c.a = a;
    if (tb_n && (tb_f != f || memcmp(&tb_c, &c, sizeof c))) text_flush();
    tb_f = f; tb_c = c;
    while (s < end && *s) {
        const Glyph *g = glyph(f, utf8_next(&s));
        if (g->w && g->h) {
            if (tb_n == TB_MAX) text_flush();
            SDL_Vertex *v = &tb_v[4 * tb_n++];
            for (int k = 0; k < 4; k++) {
                int gx = k & 1 ? g->w : 0, gy = k & 2 ? g->h : 0;
                v[k].position.x = (float)(x + g->xo + gx); v[k].position.y = (float)(y + g->yo + gy);
                v[k].tex_coord.x = (g->x + gx) * f->du; v[k].tex_coord.y = (g->y + gy) * f->dv;
                v[k].color = c;
            }
        }
        x += g->adv;
    }
    if (!tb_hold) text_flush();
}
/* word wrap; returns number of lines (draw=0 only measures). Lines before `skip` are not drawn (scrolling). */
static int text_wrap(const Font *f, int x, int y, int maxw, int line_h, const char *s, SDL_Color c, int draw, int skip, int maxlines) {
    int lines = 0;
    tb_hold++; /* the paragraph in one go */
    while (*s) {
        const char *end = s, *brk = NULL;
        int w = 0;
        while (*end && *end != '\n') {
            const char *nx = end; int adv = glyph(f, utf8_next(&nx))->adv;
            if (w + adv > maxw) break;
            w += adv;
            if (*end == ' ') brk = end;
            end = nx;
        }
        if (*end && *end != '\n' && brk) end = brk;
        if (end == s && *s && *s != '\n') utf8_next(&end); /* a single over-wide glyph */
        if (draw && lines >= skip && (maxlines <= 0 || lines - skip < maxlines))
            text_draw(f, x, y + (lines - skip) * line_h, s, end, c, 255);
        lines++;
        s = end;
        if (*s == '\n') s++;
        else while (*s == ' ') s++;
    }
    if (!--tb_hold) text_flush();
    return lines;
}

/* ================================================================ video (cutscenes, pl_mpeg + mpg123) */
typedef struct {
    plm_buffer_t *buf; plm_video_t *v;
#ifdef __PSP__
    AvcStream *hw; void *hwbuf; /* hardware H.264 path (video/NAME.pmf), else pl_mpeg on NAME.m1v */
#endif
    int open;
    SDL_Texture *tex[2]; int cur, has_frame;
    double fps, t_start; long next; int loop, ended, started;
    char name[64]; int has_audio;
} Video;

static void yuv_lut_init(void);
static void frame_to_565(plm_frame_t *f, Uint16 *dst, int pitch_px);

#ifdef __PSP__
static int hw_busy; /* the Media Engine decodes one stream at a time; a second video falls back to .m1v */
static void *hw_owner; /* the Video holding the hardware stream, closed before exit */

/* PSP sleep. The power callback (its own thread) asks the main loop to park the Media Engine decoder at a safe
 * point and waits for that, up to 10 s; waking from sleep with the decoder set up crashed the console. After
 * resume the main loop reloads the decoder and the cutscene continues from its GOP. */
/* The firmware tells us that it is about to sleep and then goes ahead: it does not wait for the callback to return, but
 * it does wait for a program that has the 4 MB "volatile" memory locked (it needs that memory itself). So we hold the
 * lock, though the memory is not used, and let go once everything is parked. The save data utility needs it too. */
static int vm_held;
static void sleep_hold(int on) {
    void *p; int n;
    if (!on) { if (__sync_lock_test_and_set(&vm_held, 0)) sceKernelVolatileMemUnlock(0); }
    else if (!vm_held && sceKernelVolatileMemTryLock(0, &p, &n) == 0) vm_held = 1;
}
static int power_cb(int unk, int arg, void *common) {
    (void)unk; (void)common;
    for (int i = 0; i < 50 && pw_req && pw_resumed; i++) sceKernelDelayThread(10000); /* asleep again before the main loop saw the last wake */
    /* STANDBY: the power switch held to switch the console off: park and autosave the same way (no resume follows) */
    if ((arg & (PSP_POWER_CB_SUSPENDING | PSP_POWER_CB_STANDBY)) && !pw_req) {
        pw_resumed = 0; pw_ack = 0; pw_req = 1;
        /* waiting here does not hold the console awake, sleep_hold does; it only ends that after 10 s if the main loop
           never gets to it */
        for (int i = 0; i < 1000 && !pw_ack; i++) sceKernelDelayThread(10000);
        pw_timeout = !pw_ack;
        sleep_hold(0);
    }
    if (arg & PSP_POWER_CB_RESUME_COMPLETE) pw_resumed = 1;
    return 0;
}
static int power_thread(SceSize args, void *argp) {
    (void)args; (void)argp;
    int cb = sceKernelCreateCallback("c09 power", power_cb, NULL);
    scePowerRegisterCallback(-1, cb);
    sceKernelSleepThreadCB();
    return 0;
}
static void power_init(void) {
    int th = sceKernelCreateThread("c09 power", power_thread, 0x11, 0x1000, 0, NULL);
    if (th >= 0) sceKernelStartThread(th, 0, NULL);
}
static void power_poll(void);
static void sd_finish(void);
static int sd_running(void); static void sd_finish(void);
static void autosave_now(const char *why);
static void persist_save(void);
/* crash guard: hwvideo.txt says "trying" while hardware video is unproven and "ok" once it has played. If the game
 * starts and finds "trying", the last attempt ended badly. Once may be a battery pulled out or an emulator window closed
 * during a logo, so it tries again ("trying2"); after a second time hardware video stays off (delete the file to
 * retry). Off after the first time, it cost The Flip Side all its videos, which have no other version. */
static int hw_state; /* 0 unknown, 1 trying, 2 ok, -1 disabled */
static const char *hw_try = "trying";
static void hw_mark(const char *st) { FILE *f = fopen("hwvideo.txt", "w"); if (f) { fputs(st, f); fclose(f); } dev_sync(); }
/* the decoder was shut down in order (exit, sleep) before a video had played long enough to count as proven: take the
 * mark back. Skipping the logos and quitting at once left "trying" behind, and the next start turned every cutscene of
 * the game off for good. */
static void hw_unmark(void) { if (hw_state == 1) { hw_state = 0; remove("hwvideo.txt"); dev_sync(); } }
static void hw_guard_init(void) {
    char b[16] = ""; FILE *f = fopen("hwvideo.txt", "r");
    if (f) { if (!fgets(b, sizeof b, f)) b[0] = 0; fclose(f); }
    if (!strcmp(b, "trying")) { hw_try = "trying2"; logf_("hardware video did not finish its first start: one more try\n"); }
    else if (!strncmp(b, "trying", 6) || !strncmp(b, "off", 3)) { hw_state = -1; hw_mark("off"); logf_("hardware video disabled (crash on a previous run); delete hwvideo.txt to retry\n"); }
    else if (!strncmp(b, "ok", 2)) hw_state = 2;
}
#endif
static int video_open(Video *vd, const char *webm_name, int loop) {
    memset(vd, 0, sizeof *vd);
    char base[128]; asset_rel(base, sizeof base, webm_name);
    char *dot = strrchr(base, '.'); if (dot) *dot = 0;
    snprintf(vd->name, sizeof vd->name, "%s", base);
    char p[512];
    int w = 0, h = 0;
#ifdef __PSP__
    snprintf(p, sizeof p, "%s/video/%s.pmf", g_assets, base);
    sd_finish(); /* the save data utility needs the memory that keeps the console from sleeping (sleep_hold): not while a decoder is set up */
    if (hw_state >= 0 && !hw_busy && (hw_state == 2 || file_exists(p)) && (vd->hwbuf = memalign(64, AVC_BUF_BYTES)) != NULL) {
        if (hw_state == 0) { hw_state = 1; hw_mark(hw_try); }
        if ((vd->hw = avc_open(p)) != NULL) { hw_busy = 1; hw_owner = vd; vd->fps = 30000.0 / 1001.0; w = 480; h = 272; }
        else { free(vd->hwbuf); vd->hwbuf = NULL; logf_("video %s: hardware decode failed, trying .m1v\n", base); }
    }
    if (!vd->hw)
#endif
    {
        snprintf(p, sizeof p, "%s/video/%s.m1v", g_assets, base);
        vd->buf = plm_buffer_create_with_filename(p);
        if (!vd->buf) { logf_("video %s missing\n", p); return -1; }
        vd->v = plm_video_create_with_buffer(vd->buf, 1);
        vd->fps = plm_video_get_framerate(vd->v);
        w = plm_video_get_width(vd->v); h = plm_video_get_height(vd->v);
    }
    vd->open = 1;
    Uint32 vfmt = fmt565;
#ifdef __PSP__
    if (vd->hw) vfmt = SDL_PIXELFORMAT_ABGR8888; /* hardware decoder's default output */
#endif
    for (int i = 0; i < 2; i++) { vd->tex[i] = SDL_CreateTexture(ren, vfmt, SDL_TEXTUREACCESS_STREAMING, w, h); SDL_SetTextureBlendMode(vd->tex[i], SDL_BLENDMODE_BLEND); }
    vd->loop = loop;
    snprintf(p, sizeof p, "%s/video/%s.mp3", g_assets, base);
    vd->has_audio = file_exists(p);
    if (vd->has_audio) snd_prep(p); /* so that sound and picture start without a gap */
    return 0;
}
static void video_close(Video *vd);
#ifdef __PSP__
static void die_release_video(void) { save_wait(); if (hw_owner) video_close(hw_owner); sd_finish(); avc_global_finish(); hw_unmark(); sleep_hold(0); }
#endif
static void video_close(Video *vd) {
    if (vd->v) plm_video_destroy(vd->v);
#ifdef __PSP__
    if (vd->hw) { avc_close(vd->hw); hw_busy = 0; hw_owner = NULL; hw_unmark(); } /* closed in order: not a crash, whatever ends the game later */
    free(vd->hwbuf);
#endif
    for (int i = 0; i < 2; i++) if (vd->tex[i]) SDL_DestroyTexture(vd->tex[i]);
    memset(vd, 0, sizeof *vd);
}
/* advance to video time vt (seconds); decodes and drops frames as needed, converts only the newest */
#ifdef __PSP__
static void power_poll(void) {
    static double retry_at;
    if (!audio_dev && now_s() >= retry_at) { /* audio failed to come back after wake: keep trying (the clock runs on it) */
        retry_at = now_s() + 2;
        if (audio_open() == 0) logf_("audio reopened late\n");
    }
    if (!pw_req) { if (!sd_running()) sleep_hold(1); return; }
    autosave_now("sleep"); persist_save(); save_wait(); /* first: the battery may run out while the console sleeps */
    Video *vd = hw_owner;
    if (vd && vd->hw) avc_suspend(vd->hw);
    avc_global_finish();
    hw_unmark(); /* switched off while asleep */
    /* go fully quiet before the console sleeps: no audio callback (it reads music/voice files from the card),
     * no GPU work in flight, no open log file */
    sd_finish(); /* nor the save data utility */
    SDL_LockMutex(pf_mx); pf_pause = 1; SDL_UnlockMutex(pf_mx); /* the preloader must not be mid-read on the card either
                                    (the lock: it may be between looking at pf_pause and setting pf_busy) */
    for (int i = 0; i < 100 && pf_busy; i++) sceKernelDelayThread(10000);
    prep_drop(1);
    pak_close(); /* reopened on the first read after wake */
    SDL_CloseAudioDevice(audio_dev); /* the audio thread and its hardware channel do not survive sleep: rebuilt on wake */
    audio_dev = 0;
    streams_park();
    sceGeDrawSync(0);
    sceDisplayWaitVblankStart();
    logf_("sleep: decoder parked%s, audio closed\n", vd ? " (cutscene playing)" : "");
    log_lock(); log_on = 0; log_unlock(); /* lines from now on are written after wake */
    dev_sync();
    pw_ack = 1;
    sleep_hold(0); /* now the console may sleep */
    /* 15 s awake (time stands still while asleep): should the wake callback ever not come, carry on instead of hanging */
    for (int i = 0; i < 750 && !pw_resumed; i++) sceKernelDelayThread(20000);
    pw_req = 0;
    sceKernelDelayThread(200000); /* let the memory stick come back before touching files */
    { /* and wait (up to 3 s more) until it really reads: a slow card made the first texture, sound and video reads
         after wake fail */
        int tries = 0;
        for (; tries < 30; tries++) { FILE *f = fopen("player.log", "rb"); if (f) { fclose(f); break; } sceKernelDelayThread(100000); }
        wake_card_ms = tries * 100;
    }
    pf_pause = 0; if (pf_sem) SDL_SemPost(pf_sem);
    log_lock(); log_on = 1; log_unlock();
    logf_("wake%s, card ready after %d ms\n", pw_timeout ? " (sleep came before the decoder was parked)" : "", 200 + wake_card_ms);
    int ns = streams_unpark(); /* before the audio thread starts reading them */
    int ar = -1;
    for (int i = 0; i < 10 && (ar = audio_open()) != 0; i++) sceKernelDelayThread(100000);
    logf_("wake: audio reopened %s, %d sound(s) back at their position\n", ar == 0 ? "ok" : SDL_GetError(), ns);
    wake_pause = 1; /* game_frame opens the pause menu if a scene is playing */
    if (vd && vd->hw) {
        if (hw_state == 0) { hw_state = 1; hw_mark(hw_try); }
        int r = avc_resume(vd->hw, (int)vd->next);
        if (r < 0) vd->ended = 1; else vd->next = r; /* video_update decodes forward to the clock's frame */
    }
}
#endif
static void video_update(Video *vd, double vt) {
    if (!vd->open || vd->ended) return;
    long target = (long)(vt * vd->fps);
    /* a looping background far behind its clock (after sleep or a long stall): jump instead of decoding every
       missed frame. Callers pass time minus t_start, so moving t_start moves their clock too. */
    if (vd->loop && target - vd->next > (long)(2 * vd->fps)) {
        vd->t_start += (double)(target - vd->next) / vd->fps;
        target = vd->next;
    }
#ifdef __PSP__
    if (vd->hw) {
        if (vd->next > target) { avc_idle(vd->hw); return; } /* a 30 fps video: every other frame has nothing to decode */
        int got_any = 0, guard = 0; const uint32_t *fr = NULL;
        /* at most ~100 ms of decoding per displayed frame (a video that falls behind catches up over the next frames
           instead of freezing the screen for seconds), and none once sleep is requested: the power callback waits
           only 3 s for the decoder to be parked, and sleeping with it set up crashes the console */
        double dl = now_s() + 0.1;
        while (vd->next <= target && guard++ < 600 && !pw_req && !(got_any && now_s() > dl)) {
            int r = avc_next(vd->hw, vd->hwbuf, &fr); /* frames depend on each other: late frames are decoded, just not shown */
            if (r <= 0) {
                double rw0 = now_s();
                if (r == 0 && vd->loop && vd->next > 0 && avc_rewind(vd->hw) == 0) {
                    static int nlog; if (nlog++ < 3) logq_("video %s looped, rewind %.1f ms\n", vd->name, (now_s() - rw0) * 1000);
                    vd->t_start += vd->next / vd->fps; target -= vd->next; vd->next = 0; continue;
                }
                vd->ended = 1; break;
            }
            got_any = 1; vd->next++;
            if (hw_state == 1 && vd->next >= 90) { hw_state = 2; hw_mark("ok"); logf_("hardware video ok\n"); }
        }
        if (got_any) {
            vd->cur ^= 1;
            void *px; int pitch;
            if (SDL_LockTexture(vd->tex[vd->cur], NULL, &px, &pitch) == 0) {
                /* the decoder leaves alpha at 0 and videos are drawn blended (fades): copy with alpha forced opaque */
                for (int y = 0; y < AVC_H; y++) {
                    const uint32_t *src = fr + y * AVC_STRIDE; uint32_t *dst = (uint32_t *)((char *)px + y * pitch);
                    for (int x = 0; x < 480; x++) dst[x] = src[x] | 0xff000000u;
                }
                SDL_UnlockTexture(vd->tex[vd->cur]);
                vd->has_frame = 1;
            }
        }
        return;
    }
#endif
    plm_frame_t *fr = NULL;
    int guard = 0;
#ifdef __PSP__
    double dl = now_s() + 0.1; /* as above */
    while (vd->next <= target && guard++ < 600 && !pw_req && !(fr && now_s() > dl)) {
#else
    while (vd->next <= target && guard++ < 600) { /* desktop --shots jumps straight to a time: decode all of it */
#endif
        plm_frame_t *f = plm_video_decode(vd->v);
        if (!f) {
            /* a file that yields nothing right after a rewind is dead (e.g. its handle died across PSP sleep): end it
               instead of rewinding forever */
            if (vd->loop && vd->next > 0) { plm_video_rewind(vd->v); vd->t_start += vd->next / vd->fps; target -= vd->next; vd->next = 0; continue; }
            vd->ended = 1; break;
        }
        fr = f; vd->next++;
    }
    if (fr) {
        vd->cur ^= 1;
        void *px; int pitch;
        if (SDL_LockTexture(vd->tex[vd->cur], NULL, &px, &pitch) == 0) {
            frame_to_565(fr, px, pitch / 2);
            SDL_UnlockTexture(vd->tex[vd->cur]);
            vd->has_frame = 1;
        }
    }
}

/* YCbCr 4:2:0 -> 565 with lookup tables (BT.601 studio range, as pl_mpeg) */
static int16_t t_rv[256], t_gu[256], t_gv[256], t_bu[256], t_y[256];
static uint16_t t_r[1024], t_g[1024], t_b[1024];
static void yuv_lut_init(void) {
    int bgr = fmt565 == SDL_PIXELFORMAT_BGR565;
    for (int i = 0; i < 256; i++) {
        int c = i - 128;
        t_rv[i] = (int16_t)((c * 104597) >> 16); t_gu[i] = (int16_t)((c * 25674) >> 16);
        t_gv[i] = (int16_t)((c * 53278) >> 16);  t_bu[i] = (int16_t)((c * 132201) >> 16);
        t_y[i] = (int16_t)(((i - 16) * 76309) >> 16);
    }
    for (int i = 0; i < 1024; i++) {
        int v = i - 384; v = v < 0 ? 0 : v > 255 ? 255 : v;
        uint16_t hi = (uint16_t)((v >> 3) << 11), lo = (uint16_t)(v >> 3);
        t_r[i] = bgr ? lo : hi; t_b[i] = bgr ? hi : lo; t_g[i] = (uint16_t)((v >> 2) << 5);
    }
}
static void frame_to_565(plm_frame_t *f, Uint16 *dst, int pitch_px) {
    int w = f->width, h = f->height;
    const uint16_t *R = t_r + 384, *G = t_g + 384, *B = t_b + 384;
    for (int y = 0; y < h; y += 2) {
        const uint8_t *y0 = f->y.data + y * f->y.width, *y1 = y0 + f->y.width;
        const uint8_t *cb = f->cb.data + (y >> 1) * f->cb.width, *cr = f->cr.data + (y >> 1) * f->cr.width;
        Uint16 *d0 = dst + y * pitch_px, *d1 = d0 + pitch_px;
        for (int x = 0; x < w; x += 2) {
            int u = *cb++, v = *cr++;
            int rr = t_rv[v], gg = t_gu[u] + t_gv[v], bb = t_bu[u], yy;
            yy = t_y[y0[x]];     d0[x]     = R[yy + rr] | G[yy - gg] | B[yy + bb];
            yy = t_y[y0[x + 1]]; d0[x + 1] = R[yy + rr] | G[yy - gg] | B[yy + bb];
            yy = t_y[y1[x]];     d1[x]     = R[yy + rr] | G[yy - gg] | B[yy + bb];
            yy = t_y[y1[x + 1]]; d1[x + 1] = R[yy + rr] | G[yy - gg] | B[yy + bb];
        }
    }
}
static void video_draw_full(Video *vd, float a) {
    if (!vd->has_frame) return;
    SDL_Texture *t = vd->tex[vd->cur];
    SDL_SetTextureAlphaMod(t, (Uint8)(a * 255));
    SDL_SetTextureBlendMode(t, a >= 1 ? SDL_BLENDMODE_NONE : SDL_BLENDMODE_BLEND);
    SDL_Rect src = {0, 1, 480, 270}; SDL_Rect d = {0, Y_OFF, 480, 270};
    SDL_RenderCopy(ren, t, &src, &d);
}

/* ================================================================ timeline */
enum { P_XPOS, P_XANCHOR, P_YPOS, P_YANCHOR, P_ZOOM, P_XZOOM, P_ALPHA, P_ROTATE, P_YZOOM, NPROP };
static const char *PROPN[NPROP] = {"xpos", "xanchor", "ypos", "yanchor", "zoom", "xzoom", "alpha", "rotate", "yzoom"};

typedef struct { float t, v; char interp; } Key;
typedef struct { int img, layer, z; float t_show, t_hide; Key *k[NPROP]; int nk[NPROP]; } Obj;
typedef struct {
    TexEnt *te; float w, h;          /* full size, virtual px */
    float cx, cy, cw, ch;            /* visible box, virtual px */
    int flip, solid, movie; SDL_Color color;
} Img;
typedef struct { float t0, t1; char who[48]; char *text; int cs; } Sub; /* cs: a SUBC line (Re-Up csbox caption) */
typedef struct { float t; int play; char file[160]; float fade; int done, asked; } Amb; /* asked: being opened ahead */
#define MAXIMG 96
#define MAXVID 2

typedef struct {
    char label[64], vo[160], next_kind[16], next[160]; /* next: up to five labels (The Flip Side's opening) */
    char ending[16]; /* the ending this scene is ("" = none): its label's end_<id>, or its END line */
    float length;
    Img img[MAXIMG]; int nimg;
    Obj *obj; int nobj; int *order;  /* draw order: by layer then z */
    Sub *sub; int nsub;
    Amb amb[16]; int namb; char amb_in[160]; /* amb_in: left playing by the scene before */
    struct { float t, pos; int done; } seek[16]; int nseek;
    Video vid[MAXVID]; int vid_img[MAXVID]; int nvid;
} Scene;

static Scene S;

/* all keyframes of the scene, in a few large blocks: one malloc per property (3000+ in a big scene) took longer than
 * reading the numbers, and left the heap in crumbs */
#define KBLOCK 1024
typedef struct KBlock { struct KBlock *next; int cap, n; Key k[]; } KBlock;
static KBlock *kblocks;
static int key_add(Obj *o, int p, const Key *k) {
    int nk = o->nk[p];
    KBlock *b = kblocks;
    int last = b && nk && o->k[p] + nk == b->k + b->n; /* this property's keys are the newest: normally they come in a row */
    if (!b || b->n + (last ? 1 : nk + 1) > b->cap) {
        int cap = nk * 2 > KBLOCK ? nk * 2 : KBLOCK;
        if (!(b = malloc(sizeof *b + (size_t)cap * sizeof(Key)))) return 0;
        b->next = kblocks; b->cap = cap; b->n = 0; kblocks = b; last = 0;
    }
    if (!last) { /* its first key, or a move to where there is room behind it */
        if (nk) memcpy(b->k + b->n, o->k[p], (size_t)nk * sizeof(Key));
        o->k[p] = b->k + b->n; b->n += nk;
    }
    b->k[b->n++] = *k; o->nk[p]++;
    return 1;
}

static void scene_free(void) {
    for (int i = 0; i < S.nvid; i++) video_close(&S.vid[i]);
    while (kblocks) { KBlock *b = kblocks; kblocks = b->next; free(b); }
    for (int i = 0; i < S.nsub; i++) free(S.sub[i].text);
    free(S.obj); free(S.sub); free(S.order);
    memset(&S, 0, sizeof S);
}

static int order_layer_z(const void *a, const void *b) {
    const Obj *x = &S.obj[*(const int *)a], *y = &S.obj[*(const int *)b];
    if (x->layer != y->layer) return x->layer - y->layer;
    if (x->z != y->z) return x->z - y->z;
    return *(const int *)a - *(const int *)b;
}

static double last_load_ms;

/* numbers in a KEY line ("-12.3456"): sscanf took most of a scene start on the PSP, which has no hardware for the
 * doubles it works in (a scene can have 5000 of these lines). Anything unusual goes to strtof. Returns NULL if none */
static const char *num_f(const char *p, float *v) {
    static const float div[] = {1, 10, 100, 1000, 10000, 100000, 1000000};
    while (*p == ' ') p++;
    const char *s = p; int neg = *p == '-', n = 0, frac = -1; Sint32 m = 0;
    if (neg) p++;
    for (; n < 8; p++) {
        if (*p >= '0' && *p <= '9') { m = m * 10 + (*p - '0'); n++; if (frac >= 0) frac++; }
        else if (*p == '.' && frac < 0) frac = 0;
        else break;
    }
    /* up to 7 digits: both numbers are exact in a float, so the division rounds as strtof would */
    if (n && n <= 7 && frac <= 6 && (*p == ' ' || !*p)) { float f = (float)m / div[frac > 0 ? frac : 0]; *v = neg ? -f : f; return p; }
    char *e; *v = strtof(s, &e);
    return e == s ? NULL : e;
}
static const char *num_i(const char *p, int *v) {
    while (*p == ' ') p++;
    int n = 0, x = 0;
    for (; *p >= '0' && *p <= '9' && n < 9; p++, n++) x = x * 10 + (*p - '0');
    *v = x;
    return n && *p == ' ' ? p : NULL;
}
/* "KEY <object> <property> <time> <value> <interpolation>"; 0 = damaged line */
static int key_line(const char *p, int *id, int *prop, Key *k) {
    if (!(p = num_i(p + 4, id))) return 0;
    while (*p == ' ') p++;
    size_t n = strcspn(p, " ");
    *prop = -1;
    for (int i = 0; i < NPROP && *prop < 0; i++) if (!strncmp(p, PROPN[i], n) && !PROPN[i][n]) *prop = i;
    if (!(p = num_f(p + n, &k->t)) || !(p = num_f(p, &k->v))) return 0;
    while (*p == ' ') p++;
    k->interp = *p;
    return *p != 0;
}

/* a timeline's text: from the preloader if it has it, else from the card */
static int tl_open(VText *t, const char *path) {
    unsigned char *raw; size_t n; int w, h, fmt;
    if (pf_take(path, &raw, &n, &w, &h, &fmt)) { t->buf = t->p = (char *)raw; return 0; }
    if (vt_open(t, path) == 0) return 0;
    mem_squeeze(); /* up to 130 KB in one piece, asked for before the old scene's textures go: without this second try */
    if (vt_open(t, path) == 0) return 0; /* the story ended at the title screen when memory was short */
    for (int i = 0; i < 6 && vf_exists(path); i++) { /* the card does not answer (knocked loose, slow to come back): 3 s more */
        SDL_Delay(500);
        if (vt_open(t, path) == 0) { logf_("%s: read at try %d\n", path, i + 3); return 0; }
    }
    return -1;
}

static int scene_load(const char *label) {
    scene_free();
    tex_stamp++;
    char p[512];
    snprintf(p, sizeof p, "%s/tl/%s.tl", g_assets, label);
    VText fp;
    double t0 = now_s(), tv = 0; t_decode = t_upload = 0;
    if (tl_open(&fp, p)) { logf_("timeline %s not found\n", p); return -1; }
    static char line[4096];
    int cap_obj = 0, cap_sub = 0, bad = 0, movies = 0; (void)movies;
    /* pass 1: mark cached textures this scene reuses, then free the rest down to the budget BEFORE loading,
       so peak memory is not old scene + new scene */
    while (vt_gets(line, sizeof line, &fp) && strncmp(line, "OBJ ", 4)) { /* the images come before the objects */
        int id, flip; char spec[300];
        if (!strncmp(line, "IMG ", 4) && sscanf(line, "IMG %d %299s %d", &id, spec, &flip) == 3 && strncmp(spec, "SOLID:", 6) && strncmp(spec, "MOVIE", 5)) {
            char rel[400], ap[512]; asset_rel(rel, sizeof rel, spec); snprintf(ap, sizeof ap, "%s/%s", g_assets, rel);
            for (int i = 0; i < MAXTEX; i++) if (texc[i].tex && !strcmp(texc[i].path, ap)) texc[i].stamp = tex_stamp;
        }
    }
    tex_trim(TEX_BUDGET);
    vt_rewind(&fp);
    while (vt_gets(line, sizeof line, &fp)) {
        line[strcspn(line, "\r\n")] = 0;
        if (!strncmp(line, "KEY ", 4)) { /* nearly every line of a big scene */
            int id, pi; Key k;
            if (!key_line(line, &id, &pi, &k) || id >= S.nobj) { bad++; continue; }
            if (pi < 0) continue;
            if (!key_add(&S.obj[id], pi, &k)) bad++;
            continue;
        }
        char kw[8]; if (sscanf(line, "%7s", kw) != 1) continue;
        if (!strcmp(kw, "SCENE")) {
            sscanf(line, "SCENE %63s %159s %f", S.label, S.vo, &S.length);
        } else if (!strcmp(kw, "IMG")) {
            int id, flip; char spec[300];
            if (sscanf(line, "IMG %d %299s %d", &id, spec, &flip) != 3 || id < 0 || id >= MAXIMG) { bad++; continue; }
            Img *im = &S.img[id]; S.nimg = id + 1 > S.nimg ? id + 1 : S.nimg;
            im->flip = flip;
            if (!strncmp(spec, "SOLID:", 6)) {
                unsigned c = 0; sscanf(spec + 7, "%x", &c); im->solid = 1;
                im->color = (SDL_Color){c >> 16, (c >> 8) & 255, c & 255, 255}; im->w = im->cw = 1920; im->h = im->ch = 1080;
            } else if (!strncmp(spec, "MOVIE:", 6) || !strncmp(spec, "MOVIE1:", 7)) {
                im->movie = 1; movies++; im->w = im->cw = 1920; im->h = im->ch = 1080;
                if (S.nvid < MAXVID) {
                    /* Movie displayables loop by default; the first game's ending movies are defined with loop=False,
                       and MOVIE1: (the Re-Up's renpy.movie_cutscene endings) plays once */
                    const char *mv = strchr(spec, ':') + 1;
                    int loop = spec[5] != '1' && strstr(mv, "end.webm") == NULL;
                    double v0 = now_s();
                    if (video_open(&S.vid[S.nvid], mv, loop) == 0) { S.vid_img[S.nvid] = id; S.nvid++; }
                    tv += now_s() - v0;
                }
            } else {
                char rel[400]; asset_rel(rel, sizeof rel, spec);
                const Crop *c = crop_find(rel);
                char ap[512]; snprintf(ap, sizeof ap, "%s/%s", g_assets, rel);
                im->te = tex_get(ap);
                if (c) {
                    im->w = c->fw / VS; im->h = c->fh / VS;
                    im->cx = c->x / VS; im->cy = c->y / VS; im->cw = c->w / VS; im->ch = c->h / VS;
                } else if (im->te) {
                    im->w = im->cw = im->te->tw / VS; im->h = im->ch = im->te->th / VS;
                }
            }
        } else if (!strcmp(kw, "OBJ")) {
            int id; Obj o = {0};
            const char *q = num_i(line + 4, &id); /* as KEY: scenes have up to 600 of these */
            if (q) q = num_i(q, &o.img);
            if (q) q = num_i(q, &o.layer);
            if (q) q = num_i(q, &o.z);
            if (q) q = num_f(q, &o.t_show);
            if (q) q = num_f(q, &o.t_hide);
            if (!q || id < 0 || id >= 8192 ||
                o.img < 0 || o.img >= MAXIMG || o.layer < 0 || o.layer > 1) { bad++; continue; }
            if (id >= cap_obj) { /* out of memory: skip the object rather than write through NULL */
                int nc = cap_obj ? cap_obj : 64; while (id >= nc) nc *= 2;
                Obj *no = realloc(S.obj, nc * sizeof(Obj)); if (!no) { bad++; continue; }
                S.obj = no; cap_obj = nc;
            }
            if (id >= S.nobj) { memset(S.obj + S.nobj, 0, (id + 1 - S.nobj) * sizeof(Obj)); S.nobj = id + 1; } /* gaps: hidden */
            S.obj[id] = o; /* a repeated id replaces the old object */
        } else if (!strcmp(kw, "SUB") || !strcmp(kw, "SUBC")) {
            if (S.nsub >= cap_sub) {
                int nc = cap_sub ? cap_sub * 2 : 32; Sub *ns = realloc(S.sub, nc * sizeof(Sub));
                if (!ns) { bad++; continue; }
                S.sub = ns; cap_sub = nc;
            }
            Sub *s = &S.sub[S.nsub];
            if (sscanf(line + strlen(kw), " %f %f %47s", &s->t0, &s->t1, s->who) != 3) { bad++; continue; }
            s->cs = kw[3] == 'C';
            S.nsub++;
            if (!strcmp(s->who, "-")) s->who[0] = 0;
            for (char *c = s->who; *c; c++) if (*c == '_') *c = ' ';
            const char *bar = strstr(line, " | ");
            s->text = strdup(bar ? bar + 3 : "");
            if (!s->text) { S.nsub--; bad++; continue; }
            for (char *c = s->text; (c = strstr(c, "\\n")); ) { *c = '\n'; memmove(c + 1, c + 2, strlen(c + 2) + 1); }
        } else if (!strcmp(kw, "AMB") && S.namb < 16) {
            Amb *a = &S.amb[S.namb]; char op[8];
            if (sscanf(line, "AMB %f %7s %159s %f", &a->t, op, a->file, &a->fade) != 4) { bad++; continue; }
            a->play = !strcmp(op, "play"); a->done = a->asked = 0; S.namb++;
        } else if (!strcmp(kw, "AMBIN")) {
            sscanf(line, "AMBIN %159s", S.amb_in);
        } else if (!strcmp(kw, "VOSEEK") && S.nseek < 16) {
            if (sscanf(line, "VOSEEK %f %f", &S.seek[S.nseek].t, &S.seek[S.nseek].pos) == 2) S.nseek++; else bad++;
        } else if (!strcmp(kw, "NEXT")) {
            sscanf(line, "NEXT %15s %159s", S.next_kind, S.next);
        } else if (!strcmp(kw, "END")) {
            sscanf(line, "END %15s", S.ending);
        }
    }
    vt_close(&fp);
    if (bad) logf_("timeline %s: %d damaged line(s) skipped (reinstall the game files if this persists)\n", label, bad);
    if (!S.label[0] || S.length < 0) { logf_("timeline %s: no SCENE line\n", label); return -1; }
    if (!S.ending[0] && !strncmp(S.label, "end_", 4)) snprintf(S.ending, sizeof S.ending, "%.15s", S.label + 4);
#ifdef __PSP__
    /* a scene that is only a movie, and the movie cannot be played (video switched off after a crash): go on at once
       instead of a minute of black screen */
    if (movies && !S.nvid && !S.nsub && !strcmp(S.vo, "-")) S.length = 0;
#endif
    S.order = malloc(sizeof(int) * (S.nobj ? S.nobj : 1));
    if (!S.order) { logf_("timeline %s: out of memory%s\n", label, heap_note()); return -1; }
    for (int i = 0; i < S.nobj; i++) S.order[i] = i;
    qsort(S.order, S.nobj, sizeof(int), order_layer_z);
    tex_trim(TEX_BUDGET);
    last_load_ms = (now_s() - t0) * 1000.0;
    /* reaches the card from the background thread: closing and syncing the log took ~12 ms of each scene start.
       t_decode includes the uploads */
    logq_("scene %s: %d images, %d objects, %d lines, load %.0f ms, textures %ld KB (peak %ld KB)%s\n"
          "  images %.0f ms (upload %.0f ms, %d preloaded), video %.0f ms\n", S.label, S.nimg,
          S.nobj, S.nsub, last_load_ms, tex_bytes_total / 1024, tex_bytes_peak / 1024, heap_note(),
          t_decode * 1000, t_upload * 1000, pf_hits, tv * 1000); pf_hits = 0;
    if (pf_alive) { log_late = 1; SDL_SemPost(pf_sem); }
    return 0;
}

/* Ren'Py's easein: cos((1 - f) * pi / 2) */
static float ease_in(float f) { return sinf(f * 1.5707963f); }

static float prop_at(const Obj *o, int p, float t) {
    const Key *k = o->k[p]; int n = o->nk[p];
    if (!n) return (p == P_ZOOM || p == P_XZOOM || p == P_YZOOM || p == P_ALPHA) ? 1.0f : 0.0f;
    int i = 0; while (i < n && k[i].t <= t) i++; /* the next key (a property has 1 to 44) */
    if (i == 0) return k[0].v;
    if (i == n || k[i].interp == 'S') return k[i - 1].v;
    float f = (t - k[i - 1].t) / (k[i].t - k[i - 1].t);
    if (k[i].interp == 'E') f = ease_in(f);
    return k[i - 1].v + (k[i].v - k[i - 1].v) * f;
}

static Video *video_for_img(int img) { for (int i = 0; i < S.nvid; i++) if (S.vid_img[i] == img) return &S.vid[i]; return NULL; }

static void draw_obj(const Obj *o, float t) {
    const Img *im = &S.img[o->img];
    float a = prop_at(o, P_ALPHA, t);
    if (a <= 0.003f) return;
    if (a > 1) a = 1;
    float zoom = prop_at(o, P_ZOOM, t), xz = prop_at(o, P_XZOOM, t);
    float sx = zoom * fabsf(xz), sy = zoom * fabsf(prop_at(o, P_YZOOM, t));
    float W = im->w * sx, H = im->h * sy;
    float x = prop_at(o, P_XPOS, t) * 1920 - prop_at(o, P_XANCHOR, t) * W;
    float y = prop_at(o, P_YPOS, t) * 1080 - prop_at(o, P_YANCHOR, t) * H;
    if (im->solid) {
        SDL_FRect d = {x * VS, y * VS + Y_OFF, W * VS, H * VS};
        SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND);
        SDL_SetRenderDrawColor(ren, im->color.r, im->color.g, im->color.b, (Uint8)(a * 255));
        SDL_RenderFillRectF(ren, &d);
        return;
    }
    if (im->movie) {
        Video *vd = video_for_img(o->img);
        if (!vd || !vd->has_frame) return;
        SDL_Texture *tx = vd->tex[vd->cur];
        SDL_SetTextureAlphaMod(tx, (Uint8)(a * 255));
        SDL_SetTextureBlendMode(tx, a >= 1 ? SDL_BLENDMODE_NONE : SDL_BLENDMODE_BLEND);
        SDL_Rect src = {0, 1, 480, 270};
        SDL_FRect d = {x * VS, y * VS + Y_OFF, W * VS, H * VS};
        SDL_RenderCopyF(ren, tx, &src, &d);
        return;
    }
    if (!im->te || !im->te->tex) return;
    int flip = (im->flip ? 1 : 0) ^ (xz < 0 ? 1 : 0);
    float cx = flip ? im->w - im->cx - im->cw : im->cx;
    SDL_FRect d = {(x + cx * sx) * VS, (y + im->cy * sy) * VS + Y_OFF, im->cw * sx * VS, im->ch * sy * VS};
    float rot = prop_at(o, P_ROTATE, t);
    SDL_SetTextureAlphaMod(im->te->tex, (Uint8)(a * 255));
    /* a picture without transparency, fully shown: copied without reading the screen back to blend with it */
    SDL_SetTextureBlendMode(im->te->tex, im->te->opaque && a >= 1 ? SDL_BLENDMODE_NONE : SDL_BLENDMODE_BLEND);
    if (rot == 0 && !flip) { SDL_RenderCopyF(ren, im->te->tex, NULL, &d); return; }
    SDL_FPoint ctr = {(x + W / 2) * VS - d.x, (y + H / 2) * VS + Y_OFF - d.y};
    SDL_RenderCopyExF(ren, im->te->tex, NULL, &d, rot, &ctr, flip ? SDL_FLIP_HORIZONTAL : SDL_FLIP_NONE);
}

static int obj_visible(const Obj *o, float t) { return t >= o->t_show && (o->t_hide < 0 || t < o->t_hide); }

/* does this object hide the whole picture? (a background, a black screen, a running movie) */
static int covers(const Obj *o, float t) {
    const Img *im = &S.img[o->img];
    if (im->movie) { const Video *vd = video_for_img(o->img); if (!vd || !vd->has_frame) return 0; }
    else if (!im->solid && (!im->te || !im->te->tex || !im->te->opaque || im->cw < 1900 || im->ch < 1060)) return 0;
    if (prop_at(o, P_ALPHA, t) < 1 || prop_at(o, P_ROTATE, t) != 0) return 0;
    float zoom = prop_at(o, P_ZOOM, t), xz = prop_at(o, P_XZOOM, t), sx = zoom * fabsf(xz), sy = zoom * fabsf(prop_at(o, P_YZOOM, t));
    float cx = (im->flip != 0) ^ (xz < 0) ? im->w - im->cx - im->cw : im->cx;
    float x = prop_at(o, P_XPOS, t) * 1920 + (cx - prop_at(o, P_XANCHOR, t) * im->w) * sx;
    float y = prop_at(o, P_YPOS, t) * 1080 + (im->cy - prop_at(o, P_YANCHOR, t) * im->h) * sy;
    return x <= .01f && y <= .01f && x + im->cw * sx >= 1919.99f && y + im->ch * sy >= 1079.99f;
}
/* everything below the topmost object that hides it is skipped. Most scenes hide little, but some keep several old
 * backgrounds under the new one: scene_0042 of the Re-Up filled the screen six times over */
static void draw_objects(float t) {
    int first = S.nobj;
    while (first > 0) { const Obj *o = &S.obj[S.order[--first]]; if (obj_visible(o, t) && covers(o, t)) break; }
    for (int k = first; k < S.nobj; k++) {
        const Obj *o = &S.obj[S.order[k]];
        if (obj_visible(o, t)) draw_obj(o, t);
    }
}

/* movies: start when their first object becomes visible; audio rides the S_MOV stream */
static void videos_update(float t) {
    for (int i = 0; i < S.nvid; i++) {
        Video *vd = &S.vid[i];
        int vis = 0; float first = 1e9f;
        for (int k = 0; k < S.nobj; k++) if (S.obj[k].img == S.vid_img[i]) {
            if (S.obj[k].t_show < first) first = S.obj[k].t_show;
            if (obj_visible(&S.obj[k], t)) vis = 1;
        }
        if (!vd->started && t >= first) {
            vd->started = 1; vd->t_start = first;
            if (vd->has_audio) {
                char rel[160]; snprintf(rel, sizeof rel, "video/%s.mp3", vd->name);
                snd_play(S_MOV, rel, 0, 0);
                double off = t - first;
                if (off > 0.05) { SDL_LockAudioDevice(audio_dev); stream_seek(&st[S_MOV], off); SDL_UnlockAudioDevice(audio_dev); }
            }
        }
        if (vd->started && vis) video_update(vd, t - vd->t_start);
    }
}

/* ================================================================ persistence (endings, settings, saves) */
#define NEND_MAX 32 /* array size; the game's own count is nend_total (endings.txt: 15 in Class of '09, 7 in the Re-Up) */
static char seen_endings[NEND_MAX][16]; static int nseen; /* in order reached (tracker lists newest first) */
static int nend_total = 15;
static int seen_tip, new_ending;
static int seen_last_video; /* The Flip Side: scene_S0999 was watched (persistent.seen_last_video_message) */

static int sd_dirty; /* a save file changed since the last copy to system save data (see sd_pump) */
static int sd_soon;  /* ... one the player saved: copy it at once. Automatic saves (every 30 s) wait for a few minutes, the title screen or the exit */
/* Saves survive power loss mid-write: write "<path>.tmp", then swap it in. The PSP's rename will not replace an
   existing file, so the old one is removed first; if power dies between the two steps, safe_open finds the .tmp. */
static FILE *safe_begin(const char *path, char *tmp, size_t n) { snprintf(tmp, n, "%s.tmp", path); return fopen(tmp, "w"); }
static int safe_commit(FILE *f, const char *path, const char *tmp) {
    int ok = fflush(f) == 0 && !ferror(f);
    fclose(f);
    if (!ok) { remove(tmp); logf_("write %s failed\n", path); return -1; }
#ifdef __PSP__
    double y0 = now_s();
    /* fclose only reaches the FAT cache. The .tmp must be on the card before the old file goes: otherwise a
     * power-off right after remove() can leave a missing or half-written save (safe_open would then promote it) */
    dev_sync();
#endif
    remove(path);
    int r = rename(tmp, path);
    if (r != 0) logf_("rename %s failed\n", tmp); /* the data is safe in the .tmp: safe_open finishes the swap */
    sd_dirty = 1; if (!strncmp(path, "saves/slot", 10) && path[10] != '0') sd_soon = 1;
#ifdef __PSP__
    dev_sync(); /* and the swap itself */
    if (now_s() - y0 > 0.1) logf_("slow: syncing %s took %.0f ms\n", path, (now_s() - y0) * 1000);
#endif
    return r == 0 ? 0 : 1;
}
static FILE *safe_open(const char *path) {
    FILE *f = fopen(path, "r");
    if (f) {
        fseek(f, 0, SEEK_END); long n = ftell(f); rewind(f);
        if (n > 0) return f;
        fclose(f); /* empty: the swap never reached the card; a complete .tmp may still be there */
    }
    char tmp[96]; snprintf(tmp, sizeof tmp, "%s.tmp", path);
    if ((f = fopen(tmp, "r"))) { /* finish an interrupted swap, but only with a .tmp that was written out */
        fseek(f, 0, SEEK_END); long n = ftell(f); fclose(f);
        if (n <= 0) { remove(tmp); return NULL; }
        remove(path); /* an empty leftover: the PSP's rename will not replace it */
        rename(tmp, path); return fopen(path, "r");
    }
    return NULL;
}
/* scenes played to their end (scene_NNNN), for hold-R skipping; saved as "seen <hex>" */
static int box_alpha = 0; /* Options > Text Box: 0 solid, 1 75%, 2 50% */
static int mark_seen = 1; /* Options > Seen Choices: 1 dims options whose scene was already played, 0 the original look */
static int text_size = 1; /* Options > Text Size: 0 Small (the original layout), 1 Medium, 2 Large */
static int start_alt; /* NEXT alt A,B,... (the openings that change with every new game, persistent.start_label_jump).
                         The Re-Up (two): 0 = B next, 1 = A next. The Flip Side (five): the next one's index. */
#define NSEEN_BITS 1024
static unsigned char seen_scene[NSEEN_BITS / 8];
/* a scene's bit in seen_scene. The Flip Side's labels are scene_S0002, and scene_S0001A to E for its openings: 0 to 99
   are their numbers, 101 on the openings */
static int scene_num(const char *label) {
    int n; char v = 0;
    if (sscanf(label, "scene_S%d%c", &n, &v) >= 1) return n < 0 || n > 99 ? -1 : v >= 'A' && v <= 'Z' ? 101 + (n - 1) * 26 + v - 'A' : n;
    if (sscanf(label, "scene_%d%c", &n, &v) < 1 || n < 0 || n >= NSEEN_BITS) return -1;
    /* a second version of a scene (0002B, 0104b, 0149B, 0150B) has its own number: with the first one's, a scene never
       played counted as seen, and R skipped through it */
    return (v == 'B' || v == 'b') && n < NSEEN_BITS / 2 ? NSEEN_BITS / 2 + n : n;
}
static int scene_seen(const char *label) { int n = scene_num(label); return n >= 0 && n < NSEEN_BITS && (seen_scene[n / 8] >> (n % 8) & 1); }
static void persist_save(void);
static void scene_mark_seen(const char *label) {
    int n = scene_num(label);
    if (n < 0 || n >= NSEEN_BITS || scene_seen(label)) return;
    seen_scene[n / 8] |= 1 << (n % 8);
    persist_save();
}
/* every save file is written whole from memory through here, so the system save data copy (sd_pack) can take the
 * bytes from memory instead of reopening ~8 files on the card (140 ms of stalled frames each time) */
static void sd_note(const char *path, const char *data, int len);
static int file_put(const char *path, const char *data, int len) {
    char tmp[96]; FILE *f = safe_begin(path, tmp, sizeof tmp);
    if (!f) { logf_("cannot write %s\n", path); return -1; }
    fwrite(data, 1, (size_t)len, f); /* a short write shows up as ferror in safe_commit */
    return safe_commit(f, path, tmp);
}
static int save_file(const char *path, const char *data, int len) {
    int r = file_put(path, data, len);
    if (r >= 0) sd_note(path, data, len);
    return r;
}
static void save_file_later(const char *path, const char *data, int len) {
    if (save_later(path, data, len)) sd_note(path, data, len); else save_file(path, data, len);
}
/* the time to stamp a save with: never earlier than the save it replaces. After a flat battery the PSP's clock starts
 * years back, and a new save then looked older than the copy in the system save data, which would replace it */
static long save_stamp(long before) { long now = (long)time(NULL); return now > before ? now : before + 1; }
static long persist_stamp;
static void persist_save(void) {
    /* ~500 bytes today (a 256-digit "seen" line, up to NEND_MAX "end" lines): sized with room, and every append
       is bounded, so a longer file can never run past the buffer; sd_complete rejects a file cut short */
    char b[2048]; int n;
#define PS_APPEND(...) do { if (n < (int)sizeof b) { int k_ = snprintf(b + n, sizeof b - n, __VA_ARGS__); n = k_ < 0 ? n : n + k_; } } while (0)
    n = snprintf(b, sizeof b, "stamp %ld\nvol %d %d\ntip %d\nnew %d\ntsize %d\nbox %d\nmark %d\n", persist_stamp = save_stamp(persist_stamp), (int)(vol_scene * 100 + .5f), (int)(vol_ui * 100 + .5f), seen_tip, new_ending, text_size, box_alpha, mark_seen);
    if (reup || flip) PS_APPEND("startalt %d\n", start_alt);
    if (flip) PS_APPEND("lastvideo %d\n", seen_last_video);
    for (int i = 0; i < nseen; i++) PS_APPEND("end %s\n", seen_endings[i]);
    PS_APPEND("seen ");
    for (int i = 0; i < NSEEN_BITS / 8; i++) PS_APPEND("%02x", seen_scene[i]);
    PS_APPEND("\n");
#undef PS_APPEND
    if (n >= (int)sizeof b) { logf_("persist.txt too long, not written\n"); return; } /* keep the last good file */
    save_file_later("persist.txt", b, n);
}
static void persist_load(void) {
    FILE *f = safe_open("persist.txt");
    if (!f) return;
    char line[600];
    while (fgets(line, sizeof line, f)) {
        int a, b; char e[16];
        if (!strncmp(line, "seen ", 5)) {
            for (int i = 0; i < NSEEN_BITS / 8; i++) { unsigned v; if (sscanf(line + 5 + 2 * i, "%2x", &v) != 1) break; seen_scene[i] = (unsigned char)v; }
            continue;
        }
        if (sscanf(line, "vol %d %d", &a, &b) == 2) { vol_scene = (a < 0 ? 0 : a > 100 ? 100 : a) / 100.f; vol_ui = (b < 0 ? 0 : b > 100 ? 100 : b) / 100.f; }
        else if (sscanf(line, "stamp %ld", &persist_stamp) == 1) continue;
        else if (sscanf(line, "tip %d", &a) == 1) seen_tip = a != 0;
        else if (sscanf(line, "tsize %d", &a) == 1 && a >= 0 && a <= 2) text_size = a;
        else if (sscanf(line, "box %d", &a) == 1 && a >= 0 && a <= 2) box_alpha = a;
        else if (sscanf(line, "mark %d", &a) == 1 && a >= 0 && a <= 1) mark_seen = a;
        else if (sscanf(line, "new %d", &a) == 1) new_ending = a != 0;
        else if (sscanf(line, "startalt %d", &a) == 1) start_alt = flip ? (a < 0 || a > 4 ? 0 : a) : a != 0;
        else if (sscanf(line, "lastvideo %d", &a) == 1) seen_last_video = a != 0;
        else if (sscanf(line, "end %15s", e) == 1 && nseen < NEND_MAX) {
            int dup = 0; for (int i = 0; i < nseen; i++) dup |= !strcmp(seen_endings[i], e);
            if (!dup) snprintf(seen_endings[nseen++], 16, "%s", e);
        }
    }
    fclose(f);
}
static void ending_reached(const char *id) {
    for (int i = 0; i < nseen; i++) if (!strcmp(seen_endings[i], id)) return;
    if (nseen < NEND_MAX) snprintf(seen_endings[nseen++], 16, "%s", id);
    new_ending = 1;
    persist_save();
}

#define NSLOT 7 /* 0 = auto */
typedef struct { int used; char label[64]; float t; long when; char desc[96]; } SaveSlot;
static SaveSlot slots[NSLOT];

/* a slot must name a scene that exists (labels are [a-z0-9_]) at a sane time; anything else is a damaged file */
static int slot_valid(const SaveSlot *sl) {
    if (!sl->label[0] || !isfinite(sl->t) || sl->t < 0 || sl->t > 36000) return 0;
    for (const char *c = sl->label; *c; c++) if (!(isalnum((unsigned char)*c) || *c == '_')) return 0;
    char p[600]; snprintf(p, sizeof p, "%s/tl/%s.tl", g_assets, sl->label);
    return vf_exists(p);
}
/* once, at the start: slot_write keeps the list current. Reading 7 files again (and waiting for an automatic save) each
 * time the list opened froze the picture for 0.3 s */
static void slots_load(void) {
    save_wait(); /* the automatic save may still be on its way to the card: read now, the list showed (and loaded) the one
                    before, or none at all between its two files being swapped */
    for (int i = 0; i < NSLOT; i++) {
        char p[64]; snprintf(p, sizeof p, "saves/slot%d.txt", i);
        FILE *f = safe_open(p); memset(&slots[i], 0, sizeof slots[i]);
        if (!f) continue;
        if (fscanf(f, "%63s %f %ld ", slots[i].label, &slots[i].t, &slots[i].when) == 3 && slot_valid(&slots[i])) {
            slots[i].used = 1;
            if (fgets(slots[i].desc, sizeof slots[i].desc, f)) slots[i].desc[strcspn(slots[i].desc, "\r\n")] = 0;
        }
        fclose(f);
    }
}
static int slot_write(int i, const char *label, float t, const char *desc) {
    double w0 = now_s();
    static int made; if (!made) { made = 1; mkdir("saves", 0777); }
    char p[64]; snprintf(p, sizeof p, "saves/slot%d.txt", i);
    long now = save_stamp(slots[i].when);
    char b[256]; int n = snprintf(b, sizeof b, "%.63s %.3f %ld\n%.95s\n", label, t, now, desc);
    if (n >= (int)sizeof b) n = (int)sizeof b - 1;
    if (i == 0) save_file_later(p, b, n); /* automatic, in the middle of a scene: written in the background */
    else if (save_file(p, b, n) < 0) return -1; /* keep showing what is really on the card */
    if (now_s() - w0 > 0.1) logf_("slow: writing save slot %d took %.0f ms\n", i, (now_s() - w0) * 1000);
    SaveSlot *sl = &slots[i]; /* no reread of all 7 files: this runs mid-scene for the autosave */
    sl->used = 1; snprintf(sl->label, sizeof sl->label, "%s", label); sl->t = t; sl->when = now;
    snprintf(sl->desc, sizeof sl->desc, "%s", desc);
    return 0;
}

/* ================================================================ system save data
 * The XMB's Saved Data Utility lists only saves made through sceUtilitySavedata. One entry,
 * PSP/SAVEDATA/CLASSOF09DATA, carries persist.txt and the 7 slot files. The local files stay the working copy
 * (fast, crash-safe, written synchronously); every change is copied to the system entry in the background: the
 * utility runs on its own threads and sd_pump advances it once per frame, so the game never stops for it.
 * At startup each file is taken from whichever copy is newer, so a save copied in from another PSP comes back. */
#ifdef __PSP__
static const char *const SD_FILES[] = {"persist.txt", "saves/slot0.txt", "saves/slot1.txt", "saves/slot2.txt",
                                       "saves/slot3.txt", "saves/slot4.txt", "saves/slot5.txt", "saves/slot6.txt"};
#define SD_NFILES (int)(sizeof SD_FILES / sizeof *SD_FILES)
#define SD_MAX 16384
/* time a save file was written: "stamp N" in persist.txt, the third field of a slot file; 0 = unknown */
static long sd_stamp(const char *data) {
    const char *st = !strncmp(data, "stamp ", 6) ? data : strstr(data, "\nstamp ");
    long w = 0; char lab[64]; float t;
    if (st) { if (sscanf(st + (*st == '\n'), "stamp %ld", &w) != 1) w = 0; }
    else if (sscanf(data, "%63s %f %ld", lab, &t, &w) != 3) w = 0;
    return w;
}
/* a save file written out whole: persist.txt ends with its "seen" line, a slot file is two lines. A cut-off file
 * still has its stamp, so without this check it would win over the good system copy and then overwrite it. */
static int sd_complete(int k, const char *data, int len) {
    if (len <= 0 || data[len - 1] != '\n') return 0;
    if (k == 0) return !strncmp(data, "stamp ", 6) && strstr(data, "\nseen ") != NULL;
    int nl = 0; for (int i = 0; i < len; i++) nl += data[i] == '\n';
    return nl == 2;
}
static int read_small(const char *path, char *buf, int cap) { /* whole file, NUL-terminated; -1 if none */
    FILE *f = safe_open(path); if (!f) return -1;
    int n = (int)fread(buf, 1, (size_t)cap - 1, f); fclose(f);
    buf[n < 0 ? 0 : n] = 0;
    return n;
}
/* what each save file holds (-1: no file): read once at startup, then kept current by save_file */
#define SD_FILE_MAX 4096
static char sd_cache[SD_NFILES][SD_FILE_MAX]; static int sd_cache_n[SD_NFILES];
static void sd_note(const char *path, const char *data, int len) {
    for (int k = 0; k < SD_NFILES; k++) if (!strcmp(SD_FILES[k], path)) {
        if (len < 0 || len >= SD_FILE_MAX) { sd_cache_n[k] = read_small(path, sd_cache[k], SD_FILE_MAX); return; }
        memcpy(sd_cache[k], data, (size_t)len); sd_cache[k][len] = 0; sd_cache_n[k] = len;
    }
}
static void sd_cache_load(void) { for (int k = 0; k < SD_NFILES; k++) sd_cache_n[k] = read_small(SD_FILES[k], sd_cache[k], SD_FILE_MAX); }
#define SD_ERR_NO_DATA 0x80110307u /* AUTOLOAD: the save directory does not exist */
static SceUtilitySavedataParam sd_p;
static char sd_buf[SD_MAX] __attribute__((aligned(64)));
static int sd_busy, sd_phase; /* sd_phase 2: shutdown requested, done when the status returns to 0 */
static double sd_last;
static int sd_fails; /* failed copies in a row: retry slowly, then wait for the next save instead of looping */
static void *sd_icon; static int sd_icon_n;
static void sd_icon_load(const char *eboot) { /* ICON0.PNG from EBOOT.PBP: shown next to the save in the XMB */
    FILE *f = fopen(eboot, "rb"); if (!f) return;
    unsigned char h[40];
    if (fread(h, 1, 40, f) == 40 && !memcmp(h, "\0PBP", 4)) {
        unsigned a = h[12] | h[13] << 8 | h[14] << 16 | (unsigned)h[15] << 24, b = h[16] | h[17] << 8 | h[18] << 16 | (unsigned)h[19] << 24;
        if (b > a && b - a < 128 * 1024 && (sd_icon = malloc(b - a)) && fseek(f, (long)a, SEEK_SET) == 0 && fread(sd_icon, 1, b - a, f) == b - a) sd_icon_n = (int)(b - a);
        else { free(sd_icon); sd_icon = NULL; }
    }
    fclose(f);
}
static int sd_start(int mode, int size) {
    memset(&sd_p, 0, sizeof sd_p);
    sd_p.base.size = sizeof sd_p;
    sceUtilityGetSystemParamInt(PSP_SYSTEMPARAM_ID_INT_LANGUAGE, &sd_p.base.language);
    sceUtilityGetSystemParamInt(PSP_SYSTEMPARAM_ID_INT_UNKNOWN, &sd_p.base.buttonSwap);
    sd_p.base.graphicsThread = 0x11; sd_p.base.accessThread = 0x13; sd_p.base.fontThread = 0x12; sd_p.base.soundThread = 0x10;
    sd_p.mode = mode; sd_p.overwrite = 1; sd_p.focus = PSP_UTILITY_SAVEDATA_FOCUS_LATEST;
    snprintf(sd_p.gameName, sizeof sd_p.gameName, "%s", g_game_id); /* PSP/SAVEDATA/<id>DATA: one entry per game */
    strcpy(sd_p.saveName, "DATA"); strcpy(sd_p.fileName, "DATA.BIN");
    sd_p.dataBuf = sd_buf; sd_p.dataBufSize = SD_MAX; sd_p.dataSize = (SceSize)size;
    /* the 1536-byte (firmware 2.00+) layout: secureVersion 0, 2 and 3 need a key, and without one the utility
     * fails with 0x80110388 (SAVE_PARAM). 1 = no key: the save is stored unencrypted. */
    sd_p.secureVersion = 1;
    if (mode == PSP_UTILITY_SAVEDATA_AUTOSAVE) {
        snprintf(sd_p.sfoParam.title, sizeof sd_p.sfoParam.title, "%s", g_title);
        snprintf(sd_p.sfoParam.savedataTitle, sizeof sd_p.sfoParam.savedataTitle, "Progress and settings");
        char when[40] = "";
        if (slots[0].used) time_text(when, sizeof when, "%b %d %Y, ", (time_t)slots[0].when);
        snprintf(sd_p.sfoParam.detail, sizeof sd_p.sfoParam.detail, "Endings found: %d of %d\n%s%s%s", nseen, nend_total,
                 slots[0].used ? "Last played: " : "", when, slots[0].used ? "" : "No game in progress");
        sd_p.sfoParam.parentalLevel = 1;
        if (sd_icon) { sd_p.icon0FileData.buf = sd_icon; sd_p.icon0FileData.bufSize = sd_p.icon0FileData.size = (SceSize)sd_icon_n; }
    }
    sleep_hold(0); /* power_poll takes it again when the utility is done */
    int r = sceUtilitySavedataInitStart(&sd_p);
    if (r < 0) { logf_("savedata: start mode %d failed %08x\n", mode, r); return -1; }
    sd_busy = 1; sd_phase = 0;
    return 0;
}
/* advance a running utility call; returns 1 when it has just finished */
static int sd_step(void) {
    if (!sd_busy) return 0;
    switch (sceUtilitySavedataGetStatus()) {
    case PSP_UTILITY_DIALOG_VISIBLE: sceUtilitySavedataUpdate(1); break;
    case PSP_UTILITY_DIALOG_QUIT: sceUtilitySavedataShutdownStart(); sd_phase = 2; break;
    case PSP_UTILITY_DIALOG_NONE: if (sd_phase == 2) { sd_busy = 0; return 1; } break;
    }
    return 0;
}
static int sd_wait(double secs) { /* run the current call to its end (startup, sleep, exit); 0 = finished */
    double t0 = now_s();
    while (sd_busy && now_s() - t0 < secs) { sd_step(); sceDisplayWaitVblankStart(); }
    return sd_busy ? -1 : 0;
}
static int sd_pack(void) { /* "C9SD 1\n" then per file "F <name> <len>\n<bytes>\n" */
    int n = snprintf(sd_buf, SD_MAX, "C9SD 1\n");
    for (int i = 0; i < SD_NFILES; i++) { /* from memory (sd_cache): no card access on the main thread */
        int len = sd_cache_n[i];
        if (len < 0) continue;
        int h = snprintf(sd_buf + n, SD_MAX - n, "F %s %d\n", SD_FILES[i], len);
        if (h < 0 || n + h + len + 1 >= SD_MAX) { logf_("savedata: too big\n"); return -1; }
        n += h; memcpy(sd_buf + n, sd_cache[i], (size_t)len); n += len; sd_buf[n++] = '\n';
    }
    return n;
}
/* once per frame: copy changed saves out when the utility is free (not during a hardware cutscene) */
static void sd_pump(void) {
    if (sd_busy) {
        if (sd_step()) {
            if (sd_p.base.result < 0) {
                if (!sd_fails) logf_("savedata: write failed %08x\n", sd_p.base.result);
                sd_dirty = ++sd_fails < 3; /* then wait for the next save (safe_commit sets sd_dirty) */
            } else {
                static int logged; /* the first copy of a run, and the first after a failure */
                if (!logged || sd_fails) logf_("savedata: copied %d bytes\n", (int)sd_p.dataSize);
                logged = 1; sd_fails = 0;
            }
            sd_last = now_s();
        }
        return;
    }
    if (!sd_dirty || hw_busy || now_s() - sd_last < (sd_fails ? 30 : sd_soon || !sd_last || script_state() == 1 /* title screen */ ? 2 : 180)) return; /* coalesce bursts; slow retries */
    int n = sd_pack();
    sd_dirty = sd_soon = 0; sd_last = now_s();
    /* counted like a failed write: retried forever, it also kept the title video (sd_pending) from ever starting */
    if (n > 0 && sd_start(PSP_UTILITY_SAVEDATA_AUTOSAVE, n) < 0) sd_dirty = ++sd_fails < 3;
}
static void sd_flush(double secs) { /* before sleep and exit: finish a running copy, then write anything pending */
    sd_wait(secs);
    if (sd_dirty && !hw_busy) { int n = sd_pack(); sd_dirty = 0; if (n > 0 && sd_start(PSP_UTILITY_SAVEDATA_AUTOSAVE, n) == 0) sd_wait(secs); }
}
/* startup, before the local files are read: bring back every file the system copy has a newer version of */
static void sd_restore(void) {
    sd_cache_load(); /* the local files as they are now; files restored below update it through save_file */
    if (sd_start(PSP_UTILITY_SAVEDATA_AUTOLOAD, 0) < 0 || sd_wait(10) < 0) { sd_dirty = 1; return; }
    unsigned res = (unsigned)sd_p.base.result;
    if (res == SD_ERR_NO_DATA) { logf_("savedata: none yet\n"); sd_dirty = 1; return; }
    if (sd_p.base.result < 0) { logf_("savedata: load failed %08x, keeping local saves\n", res); sd_dirty = 1; return; }
    int n = (int)sd_p.dataSize; if (n < 0 || n >= SD_MAX) n = 0;
    sd_buf[n] = 0;
    if (strncmp(sd_buf, "C9SD 1\n", 7)) { logf_("savedata: unknown format\n"); sd_dirty = 1; return; }
    int pos = 7, newer_local = 0, restored = 0, seen[SD_NFILES] = {0};
    while (pos < n) {
        char name[32]; int len, h;
        if (sscanf(sd_buf + pos, "F %31s %d\n%n", name, &len, &h) != 2 || len < 0 || len >= SD_FILE_MAX || pos + h + len > n) break;
        int k = -1; for (int i = 0; i < SD_NFILES; i++) if (!strcmp(SD_FILES[i], name)) k = i;
        const char *data = sd_buf + pos + h;
        pos += h + len + 1;
        if (k < 0) continue; /* only our own file names: a save never writes anywhere else */
        seen[k] = 1;
        static char in[SD_FILE_MAX]; memcpy(in, data, (size_t)len); in[len] = 0;
        if (!sd_complete(k, in, len)) { newer_local = 1; continue; } /* never restore a damaged copy */
        int have = sd_cache_n[k]; const char *cur = sd_cache[k];
        if (have >= 0 && !sd_complete(k, cur, have)) { logf_("savedata: local %s is damaged, taking the system copy\n", name); have = -1; }
        long ls = have >= 0 ? sd_stamp(cur) : -1, ss = sd_stamp(in);
        if (have >= 0 && ls >= ss) { newer_local |= have != len || memcmp(cur, in, (size_t)len); continue; }
        if (k > 0) mkdir("saves", 0777);
        if (save_file(name, in, len) >= 0) restored++;
    }
    for (int i = 0; i < SD_NFILES; i++) if (!seen[i] && sd_cache_n[i] >= 0) newer_local = 1;
    sd_dirty = newer_local; /* save_file set it for restored files, which the system copy already has */
    logf_("savedata: restored %d file(s)%s\n", restored, newer_local ? ", local copy newer" : "");
}
static void sd_finish(void) { sd_wait(3); }
static int sd_running(void) { return sd_busy; }
/* a copy to system save data is running or due (not one waiting out failed retries) */
static int sd_pending(void) { return sd_busy || (sd_dirty && !sd_fails); }
#else
static int sd_pending(void) { return 0; }
static void sd_note(const char *path, const char *data, int len) { (void)path; (void)data; (void)len; }
static void sd_pump(void) { sd_dirty = 0; }
static void sd_flush(double secs) { (void)secs; }
static void sd_restore(void) {}
#endif

/* ================================================================ fonts / shared UI */
static Font f_dlg_s[3], f_name, f_choice_s[3], f_ui, f_small, f_text, f_joy, f_cs_s[3];
#define f_dlg (f_dlg_s[text_size])
#define f_choice (f_choice_s[text_size])
#define CHOICE_PITCH (17 + text_size)
static const SDL_Color C_WHITE = {255, 255, 255, 255}, C_BLACK = {0, 0, 0, 255}, C_GREY = {0x88, 0x88, 0x88, 255},
                       C_HOVER = {0x66, 0xc1, 0xe0, 255}, C_NAME = {0x27, 0x9b, 0xe8, 255};

static void fill(int x, int y, int w, int h, Uint8 r, Uint8 g, Uint8 b, Uint8 a) {
    SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(ren, r, g, b, a);
    SDL_Rect d = {x, y, w, h}; SDL_RenderFillRect(ren, &d);
}
/* selection bar with 1 px rounded corners */
static void hl_bar(int x, int y, int w, int h, Uint8 r, Uint8 g, Uint8 b, Uint8 a) {
    fill(x + 1, y, w - 2, 1, r, g, b, a); fill(x, y + 1, w, h - 2, r, g, b, a); fill(x + 1, y + h - 1, w - 2, 1, r, g, b, a);
}

/* ================================================================ game: scene playback */
typedef struct { char text[160]; char target[64]; } Opt;
static Opt opts[8]; static int nopts, sel;
static int menu_open;
static double menu_t0;
static int laptop_open; /* menu_open as the Re-Up's laptop (NEXT screen search_engine_screen,<target>): one option */

static VText menus; /* tl/menus.txt (6 KB), read once at the start: opened at every choice, it ended the game there if the card was not back yet */
static void menus_load(void) {
    char p[512]; snprintf(p, sizeof p, "%s/tl/menus.txt", g_assets);
    if (vt_open(&menus, p) != 0) die("menus.txt missing\n");
}
static void menu_load(const char *mid) {
    nopts = 0; sel = 0;
    static char line[1024]; int in = 0;
    vt_rewind(&menus);
    while (vt_gets(line, sizeof line, &menus)) {
        line[strcspn(line, "\r\n")] = 0;
        if (!strncmp(line, "MENU ", 5)) { in = !strcmp(line + 5, mid); continue; }
        if (in && !strncmp(line, "OPT ", 4) && nopts < 8) {
            char *bar = strstr(line, " | ");
            sscanf(line, "OPT %63s", opts[nopts].target);
            snprintf(opts[nopts].text, sizeof opts[nopts].text, "%s", bar ? bar + 3 : "?");
            for (char *c = opts[nopts].text; (c = strstr(c, "\\n")); ) { *c = '\n'; memmove(c + 1, c + 2, strlen(c + 2) + 1); }
            nopts++;
        }
    }
}

/* The scene clock moves in audio buffers of 23 ms, longer than a frame (17 ms), so moving pictures and 30 fps video
 * advanced unevenly: 0 or 23 ms at a time. Between two buffers the time since the last one is added (at most one
 * buffer, minus half of one so the average stays where it was). It never runs backwards, except through clock_set. */
static double clock_shown;
static void clock_set(float t0) {
    SDL_LockAudioDevice(audio_dev);
    clock_frames = (Sint64)(t0 * RATE); clock_at = SDL_GetPerformanceCounter();
    SDL_UnlockAudioDevice(audio_dev);
    clock_shown = t0;
}
static float scene_t(void) {
    if (!clock_run || game_paused) return (float)clock_shown;
    /* no lock: the audio thread may be holding it while it reads the memory stick. A change in between is read again */
    Sint64 f; Uint64 when;
    do { f = clock_frames; when = clock_at; } while (f != clock_frames);
    double at = (double)f / RATE;
    double since = (double)(Sint64)(SDL_GetPerformanceCounter() - when) / (double)SDL_GetPerformanceFrequency();
    const double buf = 1024.0 / RATE;
    at += (since < 0 ? 0 : since > buf ? buf : since) - buf / 2;
    if (at > clock_shown) clock_shown = at;
    return (float)clock_shown;
}

/* where the vo track is at scene time t (VOSEEK table); -1 = not started yet */
static double vo_pos_at(float t, int *seek_idx) {
    int last = -1;
    for (int i = 0; i < S.nseek; i++) if (S.seek[i].t <= t) last = i;
    *seek_idx = last;
    if (last >= 0) return S.seek[last].pos + (t - S.seek[last].t);
    if (S.nseek) return -1; /* the first one starts the voice, up to 8 s into the scene (extract.py setVoiceTrack) */
    return t;
}

/* The Flip Side's secret videos: started from the endings phone, outside the story, so nothing is saved in them */
static int is_secret(const char *label) { return flip && !strncmp(label, "scene_S099", 10); }
static int end_seen_before; /* the ending now playing was reached before: X skips it */
/* the scene a NEXT jump/alt goes to; `take` (leaving the scene for real) moves an alt to its other target, once that
 * scene has started (start_scene_at): quitting while the old one still darkens left the next new game an opening short */
static int alt_next = -1;
static void next_target(char *out, size_t n, int take) {
    snprintf(out, n, "%s", S.next);
    if (strcmp(S.next_kind, "alt")) return;
    int count = 1;
    for (const char *c = out; *c; c++) count += *c == ',';
    if (count < 2) return;
    char *pick = out;
    for (int i = (reup ? !start_alt : start_alt) % count; i > 0; i--) pick = strchr(pick, ',') + 1;
    memmove(out, pick, strlen(pick) + 1);
    out[strcspn(out, ",")] = 0;
    if (take) alt_next = (start_alt + 1) % count;
}
static int next_is_jump(void) { return !strcmp(S.next_kind, "jump") || !strcmp(S.next_kind, "alt"); }
/* read ahead for scene `label`: first its timeline (up to 130 KB), then, once that is here (preload_poll), the images
 * that are not in the texture cache yet. All reading is done by the background thread */
static char pl_path[8][224]; static int npl;
static void preload_scene(const char *label) {
    long room = heap_left() - (5L << 20); /* what a scene start needs beyond the old scene: a video, texture padding */
    pf_cap = room < 0 ? 0 : room > 5L << 20 ? 5u << 20 : (size_t)room;
    char p[512]; snprintf(p, sizeof p, "%s/tl/%s.tl", g_assets, label);
    if (npl == 8 || strlen(p) >= sizeof pl_path[0]) return;
    snprintf(pl_path[npl++], sizeof pl_path[0], "%s", p);
    pf_queue(p);
}
static void preload_images(const char *tl) {
    char snd[160], op[8], p[512], first[160] = ""; float at;
    if (sscanf(tl, "SCENE %*s %159s", snd) == 1 && strcmp(snd, "-")) { asset_path(p, sizeof p, snd); snd_prep(p); }
    for (const char *a = tl; (a = strstr(a, "\nAMB ")); a++) /* the ambience it starts with, if any (as start_scene_at) */
        if (sscanf(a, "\nAMB %f %7s %159s", &at, op, snd) == 3 && at <= 1e-4f) snprintf(first, sizeof first, "%s", strcmp(op, "play") ? "" : snd);
    if (first[0]) { asset_path(p, sizeof p, first); snd_prep(p); }
    VText fp = {NULL, (char *)tl};
    char line[512];
    while (vt_gets(line, sizeof line, &fp) && strncmp(line, "OBJ ", 4)) {
        int id, flip; char spec[300];
        if (strncmp(line, "IMG ", 4) || sscanf(line, "IMG %d %299s %d", &id, spec, &flip) != 3) continue;
        if (!strncmp(spec, "SOLID:", 6) || !strncmp(spec, "MOVIE", 5)) continue;
        char ap[512]; asset_path(ap, sizeof ap, spec);
        int cached = 0;
        for (int i = 0; i < MAXTEX && !cached; i++) if (texc[i].tex && !strcmp(texc[i].path, ap)) cached = 1;
        size_t n = strlen(ap);
        if (cached || n < 4 || strcmp(ap + n - 4, ".png")) continue;
        strcpy(ap + n - 3, "c9t");
        pf_queue(ap);
    }
}
static void preload_poll(void) { /* once per frame */
    for (int i = 0; i < npl; i++) if (pl_path[i][0]) {
        int wait; const char *tl = pf_peek(pl_path[i], &wait);
        if (wait) return; /* in order: the first choice's images first */
        pl_path[i][0] = 0;
        if (tl) { preload_images(tl); return; }
    }
}
static void preload_drop(void) { npl = 0; pf_clear(); }
/* Most scenes open with "black fades in over 1.1 s", which in the original darkens the picture of the scene before: that
 * one stays up until the new one replaces it. Here a scene starts on an empty screen, so the old picture vanished at
 * once and a second of black followed. Leaving a scene for one that opens like this, game_frame first darkens the old
 * one, then starts the new one where its black is complete (and the loading is hidden by it).
 * Returns how long that fade lasts; 0 = the scene opens another way, or its timeline was not read ahead. */
static float opening_fade(const char *label) {
    char p[512], tag[32]; snprintf(p, sizeof p, "%s/tl/%s.tl", g_assets, label);
    int wait, img; float t, d;
    const char *tl = pf_peek(p, &wait);
    const char *o = tl ? strstr(tl, "\nOBJ 0 ") : NULL; /* the images are listed before it */
    if (!o || sscanf(o, "\nOBJ 0 %d 1 %*d %f", &img, &t) != 2 || t != 0) return 0;
    snprintf(tag, sizeof tag, "\nIMG %d SOLID:#000000 ", img);
    const char *im = strstr(tl, tag), *k = strstr(o, "\nKEY 0 alpha 0 0 S\nKEY 0 alpha ");
    if (!im || im > o || !k || sscanf(k, "\nKEY 0 alpha 0 0 S\nKEY 0 alpha %f 1 L", &d) != 1) return 0;
    return d > 0 && d < 5 ? d : 0;
}
static void go_main_menu(void);
static void start_scene_at(const char *label_in, float t0) {
    /* own copy: callers may pass memory that scene_load clears (S.next did, and broke every scene-to-scene jump) */
    char label[64]; snprintf(label, sizeof label, "%s", label_in);
    clock_run = 0;
    if (laptop_open) { gui_release("laptop_shell"); gui_release("laptop_screen"); gui_release("laptop_hover"); gui_release("laptop_overlay"); } /* shown once in the game */
    snd_stop(S_MOV, 0);
    int lr = scene_load(label);
    preload_drop();
    if (lr != 0) { logf_("scene %s failed to load, back to the title screen\n", label); go_main_menu(); return; }
    if (alt_next >= 0) { start_alt = alt_next; alt_next = -1; persist_save(); }
    end_seen_before = 0;
    if (S.ending[0]) {
        for (int i = 0; i < nseen; i++) if (!strcmp(seen_endings[i], S.ending)) end_seen_before = 1;
        ending_reached(S.ending);
    }
    if (is_secret(label)) {
        end_seen_before = 1; /* X skips it, as a click does in the original */
    }
    int vo_now = 0;
    if (strcmp(S.vo, "-")) {
        char p[512]; asset_path(p, sizeof p, S.vo);
        int si; double pos = vo_pos_at(t0, &si);
        for (int i = 0; i <= si; i++) S.seek[i].done = 1;
        vo_now = snd_open(S_VO, p, 0, 0, pos, 1) == 0 && pos >= 0; /* held until the clock starts, below */
    } else snd_stop(S_VO, 0);
    /* ambience: the newest event at or before t0 decides */
    int last = -1;
    for (int i = 0; i < S.namb; i++) if (S.amb[i].t <= t0 + 1e-4f) { S.amb[i].done = 1; last = i; }
    if (last >= 0) { if (S.amb[last].play) snd_play(S_AMB, S.amb[last].file, 1, t0 > 0 ? 0.5f : S.amb[last].fade); else snd_stop(S_AMB, 0); }
    prep_drop(0);
    menu_open = laptop_open = 0;
    clock_set(t0);
    SDL_LockAudioDevice(audio_dev); /* voice and clock start on the same buffer */
    if (vo_now) st[S_VO].pending = 0;
    clock_run = 1;
    SDL_UnlockAudioDevice(audio_dev);
}

/* jump within the loaded scene (hold-R skip): clock and voice track move together */
static void scene_seek(float t0) {
    clock_set(t0);
    SDL_LockAudioDevice(audio_dev);
    if (strcmp(S.vo, "-") && st[S_VO].open) {
        int si; double pos = vo_pos_at(t0, &si);
        for (int i = 0; i < S.nseek; i++) S.seek[i].done = i <= si;
        if (pos < 0) { st[S_VO].pending = 1; }
        else { stream_seek(&st[S_VO], pos); st[S_VO].active = 1; st[S_VO].pending = 0; }
    }
    SDL_UnlockAudioDevice(audio_dev);
    /* ambience: newest event at or before t0 decides (no burst of every passed event) */
    int last = -1;
    for (int i = 0; i < S.namb; i++) if (!S.amb[i].done && S.amb[i].t <= t0 + 1e-4f) { S.amb[i].done = 1; last = i; }
    if (last >= 0) { if (S.amb[last].play) snd_play(S_AMB, S.amb[last].file, 1, 0.3f); else snd_stop(S_AMB, 0.3f); }
}

static void scene_events(float t) {
    for (int i = 0; i < S.nseek; i++) if (!S.seek[i].done && t >= S.seek[i].t) {
        S.seek[i].done = 1;
        SDL_LockAudioDevice(audio_dev);
        if (st[S_VO].open && strcmp(S.vo, "-")) { stream_seek(&st[S_VO], S.seek[i].pos); st[S_VO].active = 1; st[S_VO].pending = 0; }
        SDL_UnlockAudioDevice(audio_dev);
    }
    for (int i = 0; i < S.namb; i++) {
        Amb *a = &S.amb[i];
        if (!a->done && a->play && !a->asked && t >= a->t - 4) { char p[512]; asset_path(p, sizeof p, a->file); a->asked = 1; snd_prep(p); }
        if (!a->done && t >= a->t) { a->done = 1; if (a->play) snd_play(S_AMB, a->file, 1, a->fade); else snd_stop(S_AMB, a->fade); }
    }
    videos_update(t);
}

static const Sub *sub_at(float t) {
    const Sub *cur = NULL;
    for (int i = 0; i < S.nsub; i++) if (t >= S.sub[i].t0 && t < S.sub[i].t1) cur = &S.sub[i];
    return cur;
}

/* backlog: the last lines shown, across scenes (L in game) */
#define NLOG 40
static struct { char who[48]; char text[256]; } blog[NLOG];
static int blog_n, blog_head; /* entries, next write index */
static void backlog_add(const Sub *s) {
    if (!s->text[0]) return; /* a pause between lines: it left a name with nothing under it */
    int last = (blog_head + NLOG - 1) % NLOG;
    if (blog_n && !strcmp(blog[last].text, s->text) && !strcmp(blog[last].who, s->who)) return;
    snprintf(blog[blog_head].who, sizeof blog[0].who, "%s", s->who);
    snprintf(blog[blog_head].text, sizeof blog[0].text, "%s", s->text);
    blog_head = (blog_head + 1) % NLOG; if (blog_n < NLOG) blog_n++;
}
/* the Re-Up's `csbox` lines: no text box or name, yellow text with a black outline, left edge at x 550 of 1920 and
   top at y 907 (the say window's dialogue position plus the screen's xoffset 230 / yoffset 50) */
static void draw_cs(const Sub *cur) {
    const Font *f = &f_cs_s[text_size];
    static const int cw[3] = {250, 320, 330}, cp[3] = {13, 14, 15};
    int n = text_wrap(f, 0, 0, cw[text_size], cp[text_size], cur->text, C_BLACK, 0, 0, 0);
    int y = Y_OFF + 227, x = 137;
    if (y + n * cp[text_size] > Y_OFF + 266) y = Y_OFF + 266 - n * cp[text_size];
    static const signed char o[8][2] = {{-1, -1}, {0, -1}, {1, -1}, {-1, 0}, {1, 0}, {-1, 1}, {0, 1}, {1, 1}};
    tb_hold++; /* the eight copies of the outline together, then the text (text_flush on its change of colour) */
    for (int i = 0; i < 8; i++) text_wrap(f, x + o[i][0], y + o[i][1], cw[text_size], cp[text_size], cur->text, C_BLACK, 1, 0, 0);
    text_wrap(f, x, y, cw[text_size], cp[text_size], cur->text, (SDL_Color){0xf7, 0xdd, 0x74, 255}, 1, 0, 0);
    if (!--tb_hold) text_flush();
}
static void draw_say(const Sub *cur) {
    if (cur->cs) { draw_cs(cur); return; }
    Gui *tb = gui_get("textbox");
    static const float ba[3] = {1.f, .75f, .5f};
    gui_draw("textbox", 0, (float)(270 - tb->h - tb->y), ba[box_alpha]);
    /* the later games' gui.name_xpos/ypos are 310, 80 against the first game's 360, 70 */
    if (cur->who[0]) text_draw(&f_name, NAME_X - (reup || flip ? 13 : 0), Y_OFF + NAME_Y + (reup || flip ? 2 : 0), cur->who, NULL, C_NAME, 255);
    /* Small keeps the original layout; Medium/Large use more of the notebook's width (it runs to x ~440) and
       center their (at most 3) lines in the 57 px box. A dozen long lines in the first two games would need a fourth
       row, which ran off the bottom of the screen: those use the small letters over the full width */
    static const int dw[3] = {DLG_W, 350, 350}, dp[3] = {DLG_PITCH, 17, 18};
    int z = text_size, w = dw[z];
    if (text_wrap(&f_dlg_s[z], 0, 0, w, dp[z], cur->text, C_BLACK, 0, 0, 0) > 3) { z = 0; w = 350; }
    int dy = z == 0 ? DLG_Y : 212 + (57 - 3 * dp[z]) / 2; /* 212: the third line's descenders stay on the box */
    text_wrap(&f_dlg_s[z], DLG_X, Y_OFF + dy, w, dp[z], cur->text, C_BLACK, 1, 0, 0);
}

/* one line of a choice option: its end (same breaks as text_wrap), and where the next one starts */
static const char *choice_line(const char *t);
static const char *choice_next(const char *e) { if (*e == '\n') return e + 1; while (*e == ' ') e++; return e; }
#define CHOICE_W (flip ? 194 : 216) /* fits the widened screen (238 px; The Flip Side's 218) with the highlight bar's margins */
static const char *choice_line(const char *t) {
    const char *end = t, *brk = NULL;
    int lw = 0;
    while (*end && *end != '\n') {
        const char *nx = end; int adv = glyph(&f_choice, utf8_next(&nx))->adv;
        if (lw + adv > CHOICE_W) break;
        lw += adv;
        if (*end == ' ') brk = end;
        end = nx;
    }
    if (*end && *end != '\n' && brk) end = brk;
    if (end == t && *t != '\n') utf8_next(&end); /* as text_wrap: a blank line stays a line */
    return end;
}
static void draw_choice(void) {
    if (flip) { /* its choice screen darkens the scene first: alpha 0 -> .6 in 1 s */
        double a = now_s() - menu_t0; fill(0, 0, 480, 272, 0, 0, 0, (int)(153 * (a < 0 ? 0 : a > 1 ? 1 : a)));
    }
    gui_draw("choice_window", 0, 0, 1);
    /* centered on the phone's screen (tools/assets.py LCD_DST: x 110..348, y 36..182 in choice_window.png); the
       original's fixed top (y 81) left the options sitting high */
    Gui *g = gui_get("choice_window");
    /* The Flip Side's flip phone (tools/assets.py CHOICE_ZONES): screen x 131..348, y 57..204 of 480x270 */
    const int cx = flip ? 240 : g->x + (110 + 348) / 2, cy = flip ? 131 : g->y + (36 + 182) / 2;
    int lines[8], ws[8], total = 0;
    for (int i = 0; i < nopts && i < 8; i++) {
        lines[i] = text_wrap(&f_choice, 0, 0, CHOICE_W, CHOICE_PITCH, opts[i].text, C_BLACK, 0, 0, 0);
        ws[i] = 0; /* the widest line as it is broken below: the bar of a wrapped option is as wide as its text */
        for (const char *s = opts[i].text; *s; ) { const char *e = choice_line(s); int lw = text_w(&f_choice, s, e); if (lw > ws[i]) ws[i] = lw; s = choice_next(e); }
        total += lines[i] * CHOICE_PITCH + (i ? 8 : 0);
    }
    int y = Y_OFF + cy - total / 2;
    for (int i = 0; i < nopts && i < 8; i++) {
        int x = cx - ws[i] / 2;
        /* selected: dark bar with the phone LCD's light green as text (the original's #AEB88D hover vanished on the
           green screen on a small display) */
        if (i == sel) hl_bar(x - 6, y - (text_size ? 1 : 2), ws[i] + 12, lines[i] * CHOICE_PITCH + 3, flip ? 0x16 : 0x26, flip ? 0x26 : 0x2c, flip ? 0x3a : 0x18, 235);
        /* each wrapped line centered on its own (same breaks as text_wrap) */
        /* an option whose scene was already played reads muted (on the LCD green), to help find new endings */
        int seen = mark_seen && scene_seen(opts[i].target);
        SDL_Color c = i == sel ? (seen ? (SDL_Color){0xa8, 0xb0, 0x88, 255} : (SDL_Color){0xe4, 0xec, 0xbc, 255})
                               : (seen ? (SDL_Color){0x5c, 0x66, 0x48, 255} : C_BLACK);
        if (flip) c = i == sel ? (seen ? (SDL_Color){0x86, 0x9c, 0xb8, 255} : (SDL_Color){0xc4, 0xde, 0xfa, 255}) /* its hover is #a4c8f3 */
                               : (seen ? (SDL_Color){0x5a, 0x6c, 0x7c, 255} : C_BLACK);
        int ly = y;
        for (const char *t = opts[i].text; *t; ) {
            const char *end = choice_line(t);
            text_draw(&f_choice, cx - text_w(&f_choice, t, end) / 2, ly, t, end, c, 255);
            ly += CHOICE_PITCH; t = choice_next(end);
        }
        y += lines[i] * CHOICE_PITCH + 8;
    }
}

/* search_engine_screen: the laptop over the scene, its one search result lit as if the pointer were on it (the
   original lights it on hover, with the rollover sound) */
static void draw_laptop(void) {
    gui_draw("laptop_shell", 0, 0, 1);
    gui_draw("laptop_screen", 0, 0, 1);
    static double lit_at, opened; static int lit;
    double since = now_s() - menu_t0;
    if (opened != menu_t0) { opened = menu_t0; lit = 0; } /* just opened (a time check missed slow first frames) */
    if (since > 0.4 && !lit) { lit = 1; lit_at = now_s(); sfx("MainMenuRollover"); }
    if (lit) gui_draw("laptop_hover", 0, 0, now_s() - lit_at < 0.15 ? (float)((now_s() - lit_at) / 0.15) : 1);
    gui_draw("laptop_overlay", 0, 0, 1);
}

static void draw_scene(float t) { /* the frame is cleared by the caller (main loop, shots) */
    /* layer 0, then 1. Ren'Py re-shows the say and choice screens on the screens layer at every line, after any image the
       script put there (zorder 0 both, newest on top): text stays readable over `show black onlayer screens` fades */
    draw_objects(t);
    const Sub *cur = sub_at(t);
    if (cur) draw_say(cur);
    if (menu_open && laptop_open) draw_laptop();
    else if (menu_open && nopts) draw_choice();
}

/* the scene behind the pause menu, saves, options and backlog: its pictures only. The line, caption or phone of the
   moment showed through the dark overlay as ghost letters between the menu's own */
static void draw_backdrop(void) { draw_objects(scene_t()); }

/* ================================================================ app states */
enum { ST_SPLASH, ST_MAIN, ST_GAME, ST_PAUSE, ST_SAVE, ST_LOAD, ST_OPTIONS, ST_ABOUT, ST_TRACKER, ST_QUIT, ST_BACKLOG };
static int state = ST_SPLASH, prev_state, sub_sel, sub_scroll;
static int script_state(void) { return state; }
static int script_sel(void) { return sub_sel; }
static double state_t0;
static Video splash;
static int pause_return_state;
static int nm_pending;

static void mm_video_close(void);
/* up and down in the menus' lists, with their sound */
static void sub_step(int first, int n) {
    int to = menu_step(sub_sel - first, n, B_UP, B_DOWN) + first;
    if (to != sub_sel) { sub_sel = to; sfx("MainMenuRollover"); }
}
static void set_state(int s) {
    if (state == ST_MAIN && s != ST_MAIN) mm_video_close(); /* frees the decoder and its textures for the next screen */
    prev_state = state; state = s; state_t0 = now_s(); sub_sel = 0; sub_scroll = 0;
}
static double st_time(void) { return now_s() - state_t0; }

static void release_menu_gui(void) {
    const char *names[] = {"main_menu", "text_access", "et_pda", "et_base", "et_overlay", "et_faceplate", "et_highlight",
                           "et_back", "et_scroll", "et_bubble", "newgame", "newgame_selected", "continue",
                           "continue_selected", "options", "options_selected", "about", "about_selected", "exit", "exit_selected",
                           "hover_bar", "sparkle_0", "sparkle_1"};
    for (size_t i = 0; i < sizeof names / sizeof *names; i++) gui_release(names[i]);
}

static void go_main_menu(void) {
    clock_run = 0;
    int from_phone = is_secret(S.label) || !strcmp(S.label, "scene_0999"); /* a video started from the phone */
    scene_free(); preload_drop();
    snd_stop(S_VO, 0); snd_stop(S_AMB, 0); snd_stop(S_MOV, 0);
    game_paused = 0;
    tex_stamp++; tex_trim(0);
    prep_drop(0);
    if (!st[S_BGM].active || st[S_BGM].target <= 0) snd_play(S_BGM, "audio/menu_piano.mp3", 1, 0);
    set_state(ST_MAIN);
    /* start where the player most likely goes next: the phone with its new message, or the game in progress */
    int any = 0; for (int i = 0; i < NSLOT; i++) any |= slots[i].used;
    sub_sel = new_ending || from_phone ? 5 : any ? 1 : 0;
    if (new_ending) { sfx("NewTextAlert"); nm_pending = 1; }
}

static int slot_saved; /* the slot this game was last saved to or loaded from (0: none, or the automatic one) */
static void new_game(void) {
    slot_saved = 0;
    new_ending = 0; persist_save();
    snd_stop(S_BGM, 0.7f);
    release_menu_gui();
    set_state(ST_GAME);
    start_scene_at("start", 0);
}

static void load_slot(int i) {
    if (!slots[i].used) return;
    if (i) slot_saved = i;
    snd_stop(S_BGM, 0.7f);
    release_menu_gui();
    game_paused = 0;
    snd_stop(S_AMB, 0); /* loaded from another scene's pause menu: half the scenes start no ambience of their own, and that scene's kept playing */
    set_state(ST_GAME);
    start_scene_at(slots[i].label, slots[i].t);
    if (state != ST_GAME) { logf_("save slot %d (%s) did not load\n", i, slots[i].label); slots[i].used = 0; return; }
    int own = 0; for (int k = 0; k < S.namb; k++) own |= S.amb[k].done;
    if (!own && S.amb_in[0]) snd_play(S_AMB, S.amb_in, 1, 0.5f); /* it would have been playing since an earlier scene */
}

/* save point = start of the current line (as Ren'Py does) */
static void save_point(float t, float *tp, char *desc, size_t n) {
    const Sub *cur = sub_at(t);
    const Sub *last = NULL;
    for (int i = 0; i < S.nsub; i++) if (S.sub[i].t0 <= t) last = &S.sub[i];
    if (!cur) cur = last;
    *tp = cur ? cur->t0 : 0;
    if (!cur && S.nsub) cur = &S.sub[0]; /* before the first line (a scene start): describe it by that line */
    if (cur) {
        char tmp[200]; snprintf(tmp, sizeof tmp, "%s%s%s", cur->who, cur->who[0] ? ": " : "", cur->text);
        for (char *c = tmp; *c; c++) if (*c == '\n') *c = ' ';
        snprintf(desc, n, "%s", tmp);
    } else snprintf(desc, n, "%s", S.label);
}

/* the reward scene started from the endings phone in the first two games can be paused, but the automatic save keeps
 * pointing at the game in progress ("Resume" led back into the reward) */
static int can_autosave(void);
static int can_pause(void) { return strcmp(S.label, "start") && !S.ending[0] && !is_secret(S.label); }

/* slot 0 = where you left off: at the start of the current line of the loaded scene (S is cleared on the title
 * screen, so this does nothing there). Also called before sleep and at exit, so HOME > Quit or a battery that runs
 * out during sleep loses nothing. */
static int can_autosave(void) { return S.label[0] && can_pause() && strcmp(S.label, "scene_0999"); }
static void autosave_now(const char *why) {
    if (!can_autosave()) return;
    float tp; char d[96]; save_point(scene_t(), &tp, d, sizeof d);
    if (slot_write(0, S.label, tp, d) == 0 && why) logf_("autosave (%s): %s t=%.1f\n", why, S.label, tp);
}

/* ---------------------------------------------------------------- button prompts */
/* PSP-style prompt bar: icon + label pairs ("cross", "Select", ...), right-aligned at the bottom like first-party
   games. Icons are tools/assets.py conv_buttons; labels get a soft shadow so they read on any background. */
static int prompts_y = 252; /* top row (4) for hints that must not cover the text box */
static int prompts_x = 470; /* their right edge: further left on The Flip Side's title, whose phone stands in the corner */
/* one button's picture; returns its width. draw = 0 only measures */
static int prompt_icon(const char *btn, int x, int y, int draw) {
    if (ok_circle) btn = !strcmp(btn, "cross") ? "circle" : !strcmp(btn, "circle") ? "cross" : btn;
    char nm[32]; snprintf(nm, sizeof nm, "btn_%s", btn);
    if (gui_has(nm)) {
        Gui *g = gui_get(nm);
        if (draw) gui_draw(nm, (float)x, (float)(y + (15 - g->h) / 2), 1);
        return g->w;
    }
    /* games converted before this button had a picture (L): a plain key like btn_r */
    if (draw) {
        char s[2] = {(char)toupper((unsigned char)btn[0]), 0};
        hl_bar(x, Y_OFF + y + 1, 13, 12, 0x96, 0x96, 0x9b, 255); hl_bar(x + 1, Y_OFF + y + 2, 11, 10, 0x34, 0x34, 0x37, 255);
        text_draw(&f_small, x + 7 - text_w(&f_small, s, NULL) / 2, Y_OFF + y, s, NULL, (SDL_Color){0xeb, 0xeb, 0xeb, 255}, 255);
    }
    return 13;
}
static void prompts(int n, const char *const *pairs) {
    int widths[8], total = 0;
    for (int i = 0; i < n && i < 8; i++) {
        widths[i] = prompt_icon(pairs[i * 2], 0, 0, 0) + 3 + text_w(&f_small, pairs[i * 2 + 1], NULL);
        total += widths[i] + (i ? 12 : 0);
    }
    int x = prompts_x - total, y = prompts_y;
    hl_bar(x - 7, Y_OFF + y - 1, total + 14, 18, 0, 0, 0, 150); /* on a bright scene the outline alone was not enough */
    for (int i = 0; i < n && i < 8; i++) {
        const char *label = pairs[i * 2 + 1];
        int tx = x + prompt_icon(pairs[i * 2], x, y, 1) + 3, ty = Y_OFF + y + 1;
        /* dark all round: with a shadow on one side only, the labels vanished on the Re-Up's yellow title and in daylight */
        static const signed char o[5][2] = {{-1, 0}, {1, 0}, {0, -1}, {0, 1}, {1, 1}};
        tb_hold++;
        for (int k = 0; k < 5; k++) text_draw(&f_small, tx + o[k][0], ty + o[k][1], label, NULL, (SDL_Color){0, 0, 0, 255}, 150);
        if (!--tb_hold) text_flush();
        text_draw(&f_small, tx, ty, label, NULL, (SDL_Color){0xf2, 0xf2, 0xf2, 255}, 255);
        x += widths[i] + 12;
    }
}
#define PROMPTS(...) do { static const char *const pr_[] = {__VA_ARGS__}; prompts((int)(sizeof pr_ / sizeof *pr_ / 2), pr_); } while (0)

/* ---------------------------------------------------------------- game state */
static const char *SAVE_BAD = "Autosave failed: check the Memory Stick";
static char leave_label[64]; static double leave_t0; static float leave_d; /* the scene is darkening, on its way there */
static void leave_scene(const char *label) {
    char to[64]; snprintf(to, sizeof to, "%s", label); /* own copy: S is cleared while loading */
    leave_d = held[B_R] ? 0 : opening_fade(to);
    if (leave_d > 0) { menu_open = 0; leave_t0 = now_s(); memcpy(leave_label, to, sizeof to); return; }
    start_scene_at(to, 0);
    if (state == ST_GAME) autosave_now(NULL);
}
static void game_frame(void) {
    float t = scene_t();
    if (leave_label[0]) {
        float f = (float)(now_s() - leave_t0) / leave_d;
        if (f < 1 && !pressed[B_OK] && !held[B_R]) {
            preload_poll();
            draw_objects(t); fill(0, 0, 480, 272, 0, 0, 0, (Uint8)(255 * (f < 0 ? 0 : f)));
            return;
        }
        char to[64]; memcpy(to, leave_label, sizeof to); leave_label[0] = 0;
        start_scene_at(to, leave_d);
        if (state == ST_GAME) autosave_now(NULL);
        return;
    }
    if (!strcmp(S.label, "start") && pressed[B_OK] && next_is_jump()) { /* the opening's Skip button */
        snd_stop(S_MOV, 0);
        char target[sizeof S.next]; next_target(target, sizeof target, 1);
        start_scene_at(target, 0); return;
    }
    if (end_seen_before && pressed[B_OK] && t < S.length) {
        for (int i = 0; i < S.nvid; i++) S.vid[i].ended = 1; /* never decode forward to the new time */
        snd_stop(S_MOV, 0);
        scene_seek(S.length); t = S.length;
    }
    if (pressed[B_L] && can_pause() && blog_n) { /* also with a choice open: what was just said may decide it */
        game_paused = 1; sfx("MainMenuRollover"); set_state(ST_BACKLOG); return;
    }
#ifdef __PSP__
    if (wake_pause) { /* back from sleep: the voice line would carry on while the player is still picking the PSP up */
        wake_pause = 0;
        if (can_pause() && !menu_open) { game_paused = 1; pause_return_state = ST_GAME; set_state(ST_PAUSE); return; }
    }
#endif
    if (pressed[B_START] && can_pause()) {
        game_paused = 1; pause_return_state = ST_GAME;
        autosave_now(NULL); /* whenever the player pauses */
        sfx("MainMenuPress");
        set_state(ST_PAUSE); return;
    }
    /* hold R: in a scene already played to its end, jump line by line (not while a scene video plays: decoding
       forward to the new time would stall) */
    int can_skip = scene_seen(S.label) && !menu_open;
    for (int i = 0; i < S.nvid && can_skip; i++) if (S.vid[i].open && S.vid[i].started && !S.vid[i].ended) can_skip = 0;
    static double skip_at;
    if (can_skip && held[B_R] && now_s() >= skip_at) {
        float to = S.length;
        for (int i = 0; i < S.nsub; i++) if (S.sub[i].t0 > t + 0.05f && S.sub[i].t0 < to) to = S.sub[i].t0;
        /* stop at the next video's start: starting one late means decoding forward from its first frame */
        for (int i = 0; i < S.nvid; i++) if (!S.vid[i].started) {
            float first = 1e9f;
            for (int k = 0; k < S.nobj; k++) if (S.obj[k].img == S.vid_img[i] && S.obj[k].t_show < first) first = S.obj[k].t_show;
            if (first > t && first < to) to = first;
        }
        scene_seek(to); t = to;
        skip_at = now_s() + 0.15;
    }
    /* autosave at the start of a line, at most every 30 s: HOME > Quit ends the game without a save prompt (SDL's
       exit callback sends a quit event; the main loop then shuts down cleanly), so this is what "resume where you
       left off" (triangle on the title screen) comes back to */
    {
        static const Sub *last_sub; static double last_auto; static int last_stamp = -1;
        if (last_stamp != tex_stamp) { last_stamp = tex_stamp; last_sub = NULL; } /* S is reused by every scene */
        const Sub *cur = sub_at(t);
        if (cur && cur != last_sub) backlog_add(cur);
        if (cur && cur != last_sub && !held[B_R] && now_s() - last_auto > 30 && can_autosave()) { autosave_now(NULL); last_auto = now_s(); }
        last_sub = cur;
    }
    { /* preload what comes next: the jump target in the scene's last 10 s, every option once the phone is up */
        static int pf_stamp = -1, pf_menu = -1;
        if (pf_stamp != tex_stamp && next_is_jump() && t > S.length - 10) { char nx[sizeof S.next]; next_target(nx, sizeof nx, 0); pf_stamp = tex_stamp; preload_scene(nx); }
        if (menu_open && pf_menu != tex_stamp) { pf_menu = tex_stamp; for (int i = 0; i < nopts; i++) preload_scene(opts[i].target); }
        preload_poll();
    }
    scene_events(t);
    static int first_stamp = -1, first_play; /* a new player's first scene shows what START and L do, once */
    if (first_stamp != tex_stamp) { first_stamp = tex_stamp; first_play = !nseen; for (int i = 0; i < NSEEN_BITS / 8; i++) if (seen_scene[i]) first_play = 0; }
    if (!menu_open && t >= S.length) {
        scene_mark_seen(S.label);
        if (flip && !seen_last_video && !strcmp(S.label, "scene_S0999")) { seen_last_video = 1; persist_save(); }
    }
    if (!menu_open && t >= S.length) {
        if (!strcmp(S.next_kind, "menu")) { menu_load(S.next); menu_open = 1; menu_t0 = now_s(); }
        else if (!strcmp(S.next_kind, "screen")) {
            const char *comma = strchr(S.next, ',');
            nopts = 1; sel = 0; opts[0].text[0] = 0;
            snprintf(opts[0].target, sizeof opts[0].target, "%s", comma ? comma + 1 : "");
            if (reup && comma && !strncmp(S.next, "search_engine_screen,", 21)) { menu_open = laptop_open = 1; menu_t0 = now_s(); }
            else { /* a screen this player does not draw: straight on to where it leads */
                logf_("screen %.*s not drawn, going on to %s\n", comma ? (int)(comma - S.next) : 0, S.next, opts[0].target);
                char target[64]; snprintf(target, sizeof target, "%s", opts[0].target);
                if (!target[0]) { go_main_menu(); return; }
                start_scene_at(target, 0); if (state == ST_GAME) autosave_now(NULL); return;
            }
        }
        else if (next_is_jump()) {
            char target[sizeof S.next]; next_target(target, sizeof target, 1);
            leave_scene(target);
            return;
        } else { go_main_menu(); return; }
    }
    if (menu_open && nopts == 0) { logf_("menu %s has no options, back to the title screen\n", S.next); go_main_menu(); return; }
    if (menu_open) {
        sel = menu_step(sel, nopts, B_UP, B_DOWN);
        if (pressed[B_OK] && now_s() - menu_t0 > (laptop_open ? 0.45 : 0.25)) {
            sfx("PhoneSelect");
            leave_scene(opts[sel].target);
            return;
        }
    }
    draw_scene(t);
    { /* said once, for 5 s, when automatic saves start to fail; the pause menu shows it until one works again */
        static double bad_at = -1;
        if (!save_bad) bad_at = -1; else if (bad_at < 0) bad_at = now_s();
        if (save_bad && now_s() - bad_at < 5) {
            fill(0, 0, text_w(&f_small, SAVE_BAD, NULL) + 20, 20, 0, 0, 0, 170);
            text_draw(&f_small, 10, Y_OFF + 3, SAVE_BAD, NULL, (SDL_Color){0xff, 0x70, 0x70, 255}, 255);
        }
    }
    if (!strcmp(S.label, "start") || end_seen_before) PROMPTS("cross", "Skip");
    else if (menu_open && laptop_open) PROMPTS("cross", "Click");
    else if (menu_open && nopts < 2 && blog_n) PROMPTS("l", "Backlog", "cross", "Select");
    else if (menu_open && nopts < 2) PROMPTS("cross", "Select");
    else if (menu_open && blog_n) PROMPTS("l", "Backlog", "dpad_ud", "Choose", "cross", "Select");
    else if (menu_open) PROMPTS("dpad_ud", "Choose", "cross", "Select");
    else if (first_play && t > 1.5f && t < 7 && can_pause()) { prompts_y = 4; PROMPTS("l", "Backlog", "start", "Menu"); prompts_y = 252; }
    else if (can_skip && t < 4) { prompts_y = 4; PROMPTS("r", "Hold to skip"); prompts_y = 252; }
}

/* ---------------------------------------------------------------- backlog */
static void backlog_frame(void) {
    draw_backdrop();
    fill(0, 0, 480, 272, 0, 0, 0, 200);
    text_draw(&f_ui, 40, Y_OFF + 10, "Backlog", NULL, C_WHITE, 255);
    /* sub_scroll = entries hidden below (0 = newest at the bottom) */
    if (pressed[B_UP] && sub_scroll < blog_n - 1) sub_scroll++;
    if (pressed[B_DOWN] && sub_scroll > 0) sub_scroll--;
    if (pressed[B_LEFT]) sub_scroll = sub_scroll + 5 < blog_n ? sub_scroll + 5 : blog_n - 1; /* about a screen at a time */
    if (pressed[B_RIGHT]) sub_scroll = sub_scroll > 5 ? sub_scroll - 5 : 0;
    const Font *f = &f_choice;
    int pitch = f->line_h + 1, y = 240;
    if (blog_n) { /* which line the cursor is on, counted from the oldest */
        char pos[24]; snprintf(pos, sizeof pos, "%d / %d", blog_n - sub_scroll, blog_n);
        text_draw(&f_small, 440 - text_w(&f_small, pos, NULL), Y_OFF + 14, pos, NULL, C_GREY, 255);
    }
    /* the cursor is the bottom entry: a bar and accent stripe mark it, the others are dimmed */
    for (int k = sub_scroll; k < blog_n && y > 36; k++) {
        int i = (blog_head + NLOG - 1 - k) % NLOG;
        int lines = text_wrap(f, 0, 0, 380, pitch, blog[i].text, C_WHITE, 0, 0, 0);
        int h = lines * pitch + (blog[i].who[0] ? pitch : 0);
        y -= h + 6;
        if (y < 34 && k > sub_scroll) break;
        if (y < 34) y = 34; /* one entry taller than the screen: show its start */
        int on = k == sub_scroll, yy = y;
        if (on) {
            int bh = h + 4 > 244 - y ? 244 - y : h + 4;
            hl_bar(42, Y_OFF + y - 3, 396, bh, 0xff, 0xff, 0xff, 34);
            fill(42, Y_OFF + y - 1, 2, bh - 4, 0x66, 0xc1, 0xe0, 255);
        }
        if (blog[i].who[0]) { text_draw(f, 50, Y_OFF + yy, blog[i].who, NULL, on ? C_HOVER : (SDL_Color){0x5a, 0x8c, 0xa0, 255}, 255); yy += pitch; }
        text_wrap(f, 50, Y_OFF + yy, 380, pitch, blog[i].text, on ? C_WHITE : (SDL_Color){0x9a, 0x9a, 0x9a, 255}, 1, 0, 0);
    }
    if (blog_n > 5) PROMPTS("dpad_ud", "Scroll", "dpad_lr", "Page", "circle", "Back");
    else if (blog_n > 1) PROMPTS("dpad_ud", "Scroll", "circle", "Back"); else PROMPTS("circle", "Back");
    if (pressed[B_L] || pressed[B_BACK] || pressed[B_START]) { /* back to where it was opened */
        if (prev_state == ST_PAUSE) { set_state(ST_PAUSE); return; }
        game_paused = 0; set_state(ST_GAME);
    }
}

/* ---------------------------------------------------------------- pause menu */
static const char *PAUSE_ITEMS[] = {"Resume", "Options", "Save", "Load", "Main Menu"};
static int slots_from_pause; /* the Load screen was opened from the pause menu (draws over the scene, returns there) */
/* where the Save list opens: on this game's slot, else on the first free one, else on the oldest */
static int save_slot_first(void) {
    int old = 1;
    if (slot_saved) return slot_saved;
    for (int i = 1; i < NSLOT; i++) { if (!slots[i].used) return i; if (slots[i].when < slots[old].when) old = i; }
    return old;
}
/* the original's nvl.png: black, alpha 204. Drawn as a rectangle, and the logo stays loaded: reading both from the card
 * made every pause drop six frames */
static void menu_dark(void) { fill(0, 0, 480, 272, 0, 0, 0, 204); }
static void pause_frame(void) {
    draw_backdrop();
    menu_dark();
    /* transform_logo: xalign 1.2 -> 0.88 easein 1 s, alpha 0 -> 1, yalign .2, 580x395 (the later games: 700x395) */
    float f = (float)st_time(); if (f > 1) f = 1;
    float e = ease_in(f);
    float lw = reup || flip ? 175 : 145, lh = 99, xa = 1.2f + (0.88f - 1.2f) * e;
    SDL_FRect d = {(480 - lw) * xa, (270 - lh) * 0.2f + Y_OFF, lw, lh};
    Gui *g = gui_get("logo");
    if (g->te) { SDL_SetTextureAlphaMod(g->te->tex, (Uint8)(e * 255)); SDL_RenderCopyF(ren, g->te->tex, NULL, &d); }
    int n = (int)(sizeof PAUSE_ITEMS / sizeof *PAUSE_ITEMS);
    sub_step(0, n);
    for (int i = 0; i < n; i++) {
        if (i == sub_sel) hl_bar(193, Y_OFF + 92 + i * 18 - 1, text_w(&f_ui, PAUSE_ITEMS[i], NULL) + 12, 18, 0xff, 0xff, 0xff, 40);
        if (i == sub_sel) fill(193, Y_OFF + 92 + i * 18 + 2, 2, 12, 0x66, 0xc1, 0xe0, 255);
        text_draw(&f_ui, 199, Y_OFF + 92 + i * 18, PAUSE_ITEMS[i], NULL, i == 2 && !can_autosave() ? C_GREY : i == sub_sel ? C_HOVER : (SDL_Color){0xd0, 0xd0, 0xd0, 255}, 255);
    }
    { /* clock and battery, top right */
        char info[64]; int secs, pct; SDL_PowerState ps = SDL_GetPowerInfo(&secs, &pct);
        time_text(info, sizeof info, "", time(NULL));
        int k = (int)strlen(info);
        if (pct >= 0) {
            k += snprintf(info + k, sizeof info - k, "   Battery %d%%", pct);
            if (ps == SDL_POWERSTATE_CHARGING) snprintf(info + k, sizeof info - k, " (charging)");
            else if (secs > 0) snprintf(info + k, sizeof info - k, " (%d:%02d left)", secs / 3600, secs / 60 % 60);
        }
        text_draw(&f_small, 470 - text_w(&f_small, info, NULL), Y_OFF + 6, info, NULL,
                  pct >= 0 && pct <= 15 && ps != SDL_POWERSTATE_CHARGING ? (SDL_Color){0xff, 0x70, 0x70, 255} : (SDL_Color){0xd0, 0xd0, 0xd0, 255}, 255);
    }
    if (save_bad) text_draw(&f_small, 10, Y_OFF + 6, SAVE_BAD, NULL, (SDL_Color){0xff, 0x70, 0x70, 255}, 255);
    if (blog_n) PROMPTS("l", "Backlog", "cross", "Select", "circle", "Back"); else PROMPTS("cross", "Select", "circle", "Back");
    if (pressed[B_L] && blog_n) { sfx("MainMenuRollover"); set_state(ST_BACKLOG); return; }
    if (pressed[B_START] || pressed[B_BACK] || (pressed[B_OK] && sub_sel == 0)) {
        game_paused = 0; set_state(ST_GAME); return;
    }
    if (pressed[B_OK] && !(sub_sel == 2 && !can_autosave())) { /* the reward scene is no place in the story: nothing to save */
        sfx("MainMenuPress");
        if (sub_sel == 1) { pause_return_state = ST_PAUSE; set_state(ST_OPTIONS); }
        else if (sub_sel == 2) { set_state(ST_SAVE); sub_sel = save_slot_first(); }
        else if (sub_sel == 3) { slots_from_pause = 1; set_state(ST_LOAD); }
        else if (sub_sel == 4) { go_main_menu(); }
    }
}

/* ---------------------------------------------------------------- save / load slots */
static void slots_frame(int saving) {
    static int confirm = -1;                    /* slot waiting for "Overwrite this save?" */
    static double toast_until; static int toast_ok; /* "Saved" / "Save failed" under the title */
    int ingame = saving || slots_from_pause;
    if (ingame) { draw_backdrop(); menu_dark(); }
    else { gui_draw("main_menu", 0, 0, 1); fill(0, 0, 480, 272, 0, 0, 0, 195); } /* the title art is bright in places: the grey texts need it this dark */
    text_draw(&f_ui, 40, Y_OFF + 14, saving ? "Save" : "Load", NULL, C_WHITE, 255);
    static double opened; if (opened != state_t0) { opened = state_t0; confirm = -1; toast_until = 0; } /* screen just opened */
    if (now_s() < toast_until) {
        const char *m = toast_ok ? "Saved" : "Save failed: check the Memory Stick";
        text_draw(&f_small, 440 - text_w(&f_small, m, NULL), Y_OFF + 18, m, NULL,
                  toast_ok ? (SDL_Color){0x8c, 0xe0, 0x8c, 255} : (SDL_Color){0xff, 0x70, 0x70, 255}, 255);
    }
    int first = saving ? 1 : 0;
    int n = NSLOT - first;
    if (sub_sel < first) sub_sel = first;
    if (confirm < 0) sub_step(first, n);
    for (int i = first; i < NSLOT; i++) {
        int y = Y_OFF + 40 + (i - first) * 31;
        int on = i == sub_sel;
        fill(36, y - 3, 408, 28, on ? 0x27 : 0x10, on ? 0x5b : 0x10, on ? 0x80 : 0x10, 200);
        char head[96];
        if (slots[i].used) {
            char ts[40]; time_text(ts, sizeof ts, "%b %d %Y, ", (time_t)slots[i].when);
            snprintf(head, sizeof head, "%s%s", i == 0 ? "Auto  -  " : "", ts);
        } else snprintf(head, sizeof head, "%sempty slot", i == 0 ? "Auto  -  " : "");
        text_draw(&f_small, 42, slots[i].used ? y - 1 : y + 4, head, NULL, on ? C_WHITE : (SDL_Color){0x98, 0x98, 0x98, 255}, 255);
        if (slots[i].used) {
            /* as much of the line as the row holds (it was cut after 60 letters, mid-word, with a third of the row free) */
            char d[sizeof slots[i].desc + 4]; snprintf(d, sizeof d, "%s", slots[i].desc); utf8_trim(d);
            char cut[sizeof d + 4]; const char *line = text_fit(&f_small, d, 396, cut, sizeof cut);
            text_draw(&f_small, 42, y + 11, line, NULL, (SDL_Color){0xd0, 0xd0, 0xd0, 255}, 255);
        }
    }
    int do_save = -1;
    if (confirm >= 0) { /* overwrite question over the list */
        fill(0, 0, 480, 272, 0, 0, 0, 110);
        int bx = 110, by = Y_OFF + 98, bw = 260, bh = 58;
        fill(bx, by, bw, bh, 0x12, 0x12, 0x16, 240); fill(bx, by, bw, 2, 0x66, 0xc1, 0xe0, 255);
        const char *q = "Overwrite this save?";
        text_draw(&f_ui, 240 - text_w(&f_ui, q, NULL) / 2, by + 12, q, NULL, C_WHITE, 255);
        char ts[48]; time_text(ts, sizeof ts, "Saved %b %d %Y, ", (time_t)slots[confirm].when);
        text_draw(&f_small, 240 - text_w(&f_small, ts, NULL) / 2, by + 34, ts, NULL, C_GREY, 255);
        PROMPTS("cross", "Overwrite", "circle", "Cancel");
        if (pressed[B_OK]) { do_save = confirm; confirm = -1; }
        else if (pressed[B_BACK] || pressed[B_START]) { sfx("MainMenuRollover"); confirm = -1; }
        if (do_save < 0) return;
    } else {
        if (saving) PROMPTS("cross", "Save", "circle", "Back");
        else if (slots[sub_sel].used) PROMPTS("cross", "Load", "circle", "Back");
        else PROMPTS("circle", "Back"); /* an empty slot */
        if (pressed[B_BACK] || pressed[B_START]) {
            sfx("MainMenuPress");
            if (saving) { set_state(ST_PAUSE); sub_sel = 2; }
            else if (slots_from_pause) { set_state(ST_PAUSE); sub_sel = 3; }
            else { set_state(ST_MAIN); sub_sel = 1; }
            return;
        }
        if (pressed[B_OK]) {
            if (saving && slots[sub_sel].used) { sfx("MainMenuRollover"); confirm = sub_sel; return; }
            if (saving) do_save = sub_sel;
            else if (slots[sub_sel].used) {
                sfx("MainMenuPress");
                if (slots_from_pause) { slots_from_pause = 0; }
                load_slot(sub_sel);
                return;
            }
        }
    }
    if (do_save >= 0) {
        sfx("MainMenuPress");
        float tp; char d[96]; save_point(scene_t(), &tp, d, sizeof d);
        toast_ok = slot_write(do_save, S.label, tp, d) == 0; if (toast_ok) slot_saved = do_save;
        toast_until = now_s() + 1.6;
    }
}

/* ---------------------------------------------------------------- options */
static void options_frame(void) {
    int from_game = pause_return_state == ST_PAUSE;
    if (from_game) { draw_backdrop(); menu_dark(); }
    else { gui_draw("main_menu", 0, 0, 1); fill(0, 0, 480, 272, 0, 0, 0, 195); } /* the title art is bright in places: the grey texts need it this dark */
    text_draw(&f_ui, 40, Y_OFF + 14, "Options", NULL, C_WHITE, 255);
    enum { NOPT = 6, O_RETURN = NOPT - 1 };
    const char *labels[NOPT] = {"Scene Volume", "UI Volume", "Text Size", "Text Box", "Seen Choices", "Return"};
    float *vals[] = {&vol_scene, &vol_ui};
    sub_step(0, NOPT);
    for (int i = 0; i < NOPT; i++) {
        int y = Y_OFF + 46 + i * 24; /* the last row stays above the preview of the text box and its name (y 189) */
        if (i == sub_sel) { hl_bar(52, y - 4, 358, 24, 0xff, 0xff, 0xff, 40); fill(52, y + 2, 2, 12, 0x66, 0xc1, 0xe0, 255); }
        text_draw(&f_ui, 60, y, labels[i], NULL, i == sub_sel ? C_HOVER : (SDL_Color){0xd0, 0xd0, 0xd0, 255}, 255);
        if (i < 2) {
            fill(200, y + 6, 200, 6, 0x60, 0x60, 0x60, 255);
            fill(200, y + 6, (int)(200 * *vals[i]), 6, i == sub_sel ? 0x66 : 0xaa, i == sub_sel ? 0xc1 : 0xaa, i == sub_sel ? 0xe0 : 0xaa, 255);
        } else if (i >= 2 && i <= 4) {
            static const char *sz[3][3] = {{"Small", "Medium", "Large"}, {"Solid", "75%", "50%"}, {"Off", "Dimmed", NULL}};
            int cur = i == 2 ? text_size : i == 3 ? box_alpha : mark_seen;
            for (int k = 0; k < 3 && sz[i - 2][k]; k++)
                text_draw(&f_ui, 200 + k * 70, y, sz[i - 2][k], NULL, k == cur ? (i == sub_sel ? C_HOVER : C_WHITE) : (SDL_Color){0x90, 0x90, 0x90, 255}, 255);
        }
    }
    if (sub_sel >= 2 && sub_sel <= 4) {
        int *v = sub_sel == 2 ? &text_size : sub_sel == 3 ? &box_alpha : &mark_seen, top = sub_sel == 4 ? 1 : 2;
        if (pressed[B_LEFT] && *v > 0) { (*v)--; sfx("MainMenuRollover"); }
        if (pressed[B_RIGHT] && *v < top) { (*v)++; sfx("MainMenuRollover"); }
    }
    if (sub_sel < 2) {
        float *v = vals[sub_sel];
        int step = (int)(*v * 10 + 0.5f), to = step - (pressed[B_LEFT] && step > 0) + (pressed[B_RIGHT] && step < 10);
        if (to != step) { *v = to / 10.0f; if (sub_sel == 1) sfx("MainMenuRollover"); }
    }
    if (sub_sel == 2 || sub_sel == 3) { /* preview the size and the box on the scene's line, or, between lines and from the title screen, on a sample */
        static const Sub sample = {.who = "Nicole", .text = "This is how the text looks."};
        const Sub *cur = from_game ? sub_at(scene_t()) : NULL;
        draw_say(cur && !cur->cs && cur->text[0] ? cur : &sample);
        prompts_y = 14; /* the box covers the bottom row */
    }
    if (sub_sel == O_RETURN) PROMPTS("cross", "Select", "circle", "Back"); else PROMPTS("dpad_lr", "Adjust", "circle", "Back");
    prompts_y = 252;
    if (pressed[B_BACK] || pressed[B_START] || (pressed[B_OK] && sub_sel == O_RETURN)) {
        persist_save(); sfx("MainMenuPress");
        set_state(from_game ? ST_PAUSE : ST_MAIN); sub_sel = from_game ? 1 : 2;
    }
}

/* ---------------------------------------------------------------- about */
static char *about_txt;
static void about_frame(void) {
    /* white text over the dimmed title art in all three, as The Flip Side has it (menu_backtray.png). The first two games
       lay about_feather.png over their title picture; on its own, over game_menu.png, it was a few stray streaks, and
       the tabs not chosen were grey on grey */
    const SDL_Color ink = C_WHITE;
    gui_draw("main_menu", 0, 0, 1); fill(0, 0, 480, 272, 0, 0, 0, 195);
    static int tab; static double opened;
    if (opened != state_t0) { opened = state_t0; tab = 0; } /* screen just opened (a time check missed slow first frames) */
    const char *tabs[] = {"ABOUT", "ACTORS", "ARTISTS"};
    if (pressed[B_LEFT]) { tab = (tab + 2) % 3; sub_scroll = 0; sfx("MainMenuRollover"); }
    if (pressed[B_RIGHT]) { tab = (tab + 1) % 3; sub_scroll = 0; sfx("MainMenuRollover"); }
    for (int i = 0; i < 3; i++)
        text_draw(&f_ui, 40 + i * 70, Y_OFF + 14, tabs[i], NULL, i == tab ? ink : (SDL_Color){0x90, 0x90, 0x90, 255}, 255);
    /* section text */
    char key[16]; snprintf(key, sizeof key, "#%s\n", tabs[tab]);
    const char *s = about_txt ? strstr(about_txt, key) : NULL;
    int more = 0; /* longer than the page */
    if (s) {
        s += strlen(key);
        const char *e = strstr(s, "\n#"); if (!e) e = s + strlen(s);
        char *sec = malloc(e - s + 1);
        if (!sec) goto prompts;
        memcpy(sec, s, e - s); sec[e - s] = 0;
        if (pressed[B_DOWN]) sub_scroll++;
        if (pressed[B_UP] && sub_scroll > 0) sub_scroll--;
        if (tab == 1) { /* two columns */
            int y = Y_OFF + 40, line = 0, nl = 0;
            for (const char *c = sec; *c; c++) if (*c != '\n' && (c == sec || c[-1] == '\n')) nl++; /* drawn lines: strtok skips blank ones */
            int fit = (250 - 40) / 12 + 1;
            more = nl > fit;
            if (sub_scroll > nl - fit) sub_scroll = more ? nl - fit : 0;
            for (char *l = strtok(sec, "\n"); l; l = strtok(NULL, "\n"), line++) {
                if (line < sub_scroll) continue;
                if (y > 250) break;
                char *tabc = strchr(l, '\t');
                if (tabc) { *tabc = 0; text_draw(&f_small, 150, y, tabc + 1, NULL, ink, 255); }
                text_draw(&f_small, 40, y, l, NULL, ink, 255);
                y += 12;
            }
        } else {
            int total = text_wrap(&f_small, 40, Y_OFF + 40, 220, 13, sec, C_BLACK, 0, 0, 0);
            more = total > 16;
            if (sub_scroll > total - 16) sub_scroll = more ? total - 16 : 0; /* stop once the end is visible */
            text_wrap(&f_small, 40, Y_OFF + 40, 220, 13, sec, ink, 1, sub_scroll, 16);
        }
        free(sec);
    }
prompts:
    if (more) PROMPTS("dpad_lr", "Tab", "dpad_ud", "Scroll", "circle", "Back"); else PROMPTS("dpad_lr", "Tab", "circle", "Back");
    if (pressed[B_BACK] || pressed[B_START] || pressed[B_OK]) { sfx("MainMenuPress"); set_state(ST_MAIN); sub_sel = 3; }
}

/* ---------------------------------------------------------------- ending tracker (the phone) */
typedef struct { char id[8], from[32], preview[64]; char *text; } EndingInfo;
static EndingInfo endinfo[NEND_MAX]; static int nendinfo;
static void endings_load(void) {
    char p[512]; snprintf(p, sizeof p, "%s/endings.txt", g_assets);
    FILE *f = fopen(p, "r"); if (!f) return;
    static char line[4096];
    while (nendinfo < NEND_MAX && fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (strncmp(line, "E ", 2)) continue;
        char *a = line + 2, *b = strchr(a, '\t'); if (!b) continue; *b++ = 0;
        char *c = strchr(b, '\t'); if (!c) continue; *c++ = 0;
        char *d = strchr(c, '\t'); if (!d) continue; *d++ = 0;
        EndingInfo *e = &endinfo[nendinfo++];
        snprintf(e->id, sizeof e->id, "%s", a); snprintf(e->from, sizeof e->from, "%s", b); snprintf(e->preview, sizeof e->preview, "%s", c);
        e->text = strdup(d);
        for (char *x = e->text; (x = strstr(x, "\\n")); ) { *x = '\n'; memmove(x + 1, x + 2, strlen(x + 2) + 1); }
    }
    fclose(f);
    if (nendinfo > 0) nend_total = nendinfo; /* the tracker's "n/15", "n/7" or "n/5" */
    for (int i = 0; i < nendinfo; i++) nend_total -= !strcmp(endinfo[i].id, "0000"); /* The Flip Side's extra message */
}
static const EndingInfo *ending_info(const char *id) { for (int i = 0; i < nendinfo; i++) if (!strcmp(endinfo[i].id, id)) return &endinfo[i]; return NULL; }
/* an "end" line in persist.txt that is no ending of this game (a damaged line, another game's file) counted towards the
   videos, and towards a phone with nothing in its list */
static void endings_check(void) {
    int n = 0;
    if (!nendinfo) return;
    for (int i = 0; i < nseen; i++) {
        if (!ending_info(seen_endings[i]) || !strcmp(seen_endings[i], "0000")) { logf_("persist.txt: no ending %s\n", seen_endings[i]); continue; }
        if (n != i) memcpy(seen_endings[n], seen_endings[i], sizeof seen_endings[n]);
        n++;
    }
    nseen = n;
}

/* the phone's list, top to bottom: an ending's message, a secret video (starts its scene) or the thank-you message */
typedef struct { const char *from, *preview, *scene; const EndingInfo *msg; } TrackRow;
static int tracker_rows(TrackRow *rows) {
    int n = 0;
    if (flip && seen_last_video) {
        const EndingInfo *ty = ending_info("0000");
        if (ty) rows[n++] = (TrackRow){ty->from, ty->preview, NULL, ty};
    }
    if (!flip && nseen >= nend_total) rows[n++] = (TrackRow){"UNKNOWN", "VIDEO MESSAGE", "scene_0999", NULL};
    for (int i = nseen - 1; i >= 0; i--) { /* newest first */
        if (flip) { /* its three videos arrive with the 2nd, 4th and 5th ending, each just above that ending */
            if (i == 4) rows[n++] = (TrackRow){"UNKNOWN", "VIDEO: IT ENDS WITH YOU", "scene_S0999", NULL};
            if (i == 3) rows[n++] = (TrackRow){"UNKNOWN", "VIDEO: STOP PLAYING", "scene_S0998", NULL};
            if (i == 1) rows[n++] = (TrackRow){"UNKNOWN", "VIDEO: WE'RE WATCHING", "scene_S0997", NULL};
        }
        const EndingInfo *ei = ending_info(seen_endings[i]);
        if (ei) rows[n++] = (TrackRow){ei->from, ei->preview, NULL, ei};
    }
    return n;
}

static const EndingInfo *tracker_msg; /* the message being read (NULL: the list) */
static int tracker_popup;
static void tracker_count(int x, const char *s) {
    if (!flip) { /* white with a blue outline; The Flip Side's are plain */
        SDL_Color out = {0x23, 0x70, 0xbe, 255};
        for (int dx = -1; dx <= 1; dx++) for (int dy = -1; dy <= 1; dy++) if (dx || dy) text_draw(&f_joy, x + dx, Y_OFF + 32 + dy, s, NULL, out, 255);
    }
    text_draw(&f_joy, x, Y_OFF + (flip ? 33 : 32), s, NULL, C_WHITE, 255);
}
/* the original's scrollbar at the screen's right edge, only when there is more than fits */
static void tracker_scroll(int top, int shown, int total) {
    if (total > shown) gui_draw("et_scroll", flip ? 371 : 390, (float)((flip ? 67 : 61) + (flip ? 110 : 98) * top / (total - shown)), 1);
}
static void tracker_frame(void) {
    /* layout from the original screens (1080p px / 4): list viewport x 260 y 230, rows 70 tall, text x+25. The Flip
       Side's phone is widened by 100 px here (tools/assets.py PHONE_ZONES), its list starts at y 266 */
    const int lx = flip ? 115 : 71, ly = flip ? 66 : 57, px = flip ? 214 : 172, vis = flip ? 9 : 8;
    if (flip) gui_draw("main_menu", 0, 0, 1); /* its phone leaves the title screen visible around it */
    gui_draw("et_pda", 0, 0, 1);
    gui_draw("et_base", 0, 0, 1);
    char cnt[16]; snprintf(cnt, sizeof cnt, "%d/%d", nseen, nend_total);
    tracker_count(flip ? 212 : 101, cnt);
    if (flip) snprintf(cnt, sizeof cnt, "%d/3", nseen >= 5 ? 3 : nseen >= 4 ? 2 : nseen >= 2 ? 1 : 0); /* (the original says 0/3 at three endings, with the first video in the list) */
    else snprintf(cnt, sizeof cnt, "%d/1", nseen >= nend_total);
    tracker_count(flip ? 268 : 172, cnt);
    if (!flip) {
        char clk[16]; struct tm *tm = local_tm(time(NULL)); /* two digits for the hour, as in the original */
        if (!tm || !strftime(clk, sizeof clk, clock_24 ? "%H:%M" : "%I:%M %p", tm)) clk[0] = 0;
        text_draw(&f_joy, 310, Y_OFF + 15, clk, NULL, (SDL_Color){0, 0, 0xcc, 255}, 255);
    }

    TrackRow rows[NEND_MAX + 4];
    int nrows = tracker_rows(rows), msg_more = 0;
    if (sub_sel >= nrows) sub_sel = 0;
    if (!tracker_msg) {
        if (nrows && !tracker_popup) {
            int to = menu_step(sub_sel, nrows, B_UP, B_DOWN);
            if (pressed[B_LEFT]) to = sub_sel > vis ? sub_sel - vis : 0; /* a page at a time, as in the messages */
            if (pressed[B_RIGHT]) to = sub_sel + vis < nrows ? sub_sel + vis : nrows - 1;
            if (to != sub_sel) { sub_sel = to; sfx("Phone_button"); }
        }
        if (sub_sel < sub_scroll) sub_scroll = sub_sel;
        if (sub_sel >= sub_scroll + vis) sub_scroll = sub_sel - vis + 1;
        for (int r = sub_scroll; r < nrows && r < sub_scroll + 9; r++) {
            int y = Y_OFF + ly + (r - sub_scroll) * 17;
            int on = r == sub_sel;
            if (on && !flip) gui_draw("et_highlight", (float)(lx - 6), (float)(y - Y_OFF), 1);
            Gui *hl = on && flip ? gui_get("et_highlight") : NULL; /* 5 px wider than its picture: its longest row ended on the bar's edge */
            if (hl && hl->te) { SDL_SetTextureAlphaMod(hl->te->tex, 255); SDL_RenderCopy(ren, hl->te->tex, NULL, &(SDL_Rect){lx - 6, y + 3, hl->w + 5, hl->h}); }
            SDL_Color c = on ? C_WHITE : C_BLACK; char cut[96];
            text_draw(&f_text, lx, y + 3, rows[r].from, NULL, c, 255);
            /* four of the first game's previews ran past the bar, white on white, one up to the edge of the screen */
            text_draw(&f_text, px, y + 3, text_fit(&f_text, rows[r].preview, flip ? 156 : 210, cut, sizeof cut), NULL, c, 255);
        }
        tracker_scroll(sub_scroll, vis, nrows);
    } else {
        int w = flip ? 252 : 318;
        if (pressed[B_DOWN]) sub_scroll++;
        if (pressed[B_UP] && sub_scroll > 0) sub_scroll--;
        if (pressed[B_RIGHT]) sub_scroll += 11; /* a page at a time */
        if (pressed[B_LEFT]) sub_scroll = sub_scroll > 11 ? sub_scroll - 11 : 0;
        int total = text_wrap(&f_text, 0, 0, w, 13, tracker_msg->text, C_BLACK, 0, 0, 0);
        msg_more = total > 12;
        if (sub_scroll > total - 12) sub_scroll = total > 12 ? total - 12 : 0; /* stop once the end is visible */
        text_wrap(&f_text, lx - (flip ? 0 : 3), Y_OFF + ly, w, 13, tracker_msg->text, C_BLACK, 1, sub_scroll, 12);
        tracker_scroll(sub_scroll, 12, total);
    }
    gui_draw("et_back", flip ? 116 : 66, flip ? 227 : 226, 1);
    gui_draw("et_overlay", 0, 0, 1);
    gui_draw("et_faceplate", 0, 0, 1);
    if (flip) fill(0, 253, 480, 19, 0, 0, 0, 170); /* the prompts would be white on its silver case */
    if (tracker_popup) {
        if (flip) { /* next to the videos counter, its text enlarged (conv_flip_menu) */
            gui_draw("et_bubble", 299, 26, 1);
            text_draw(&f_ui, 365 - text_w(&f_ui, "WHATEVER", NULL) / 2, Y_OFF + 134, "WHATEVER", NULL, (SDL_Color){0xff, 0x7c, 0xc0, 255}, 255);
        } else {
            gui_draw("et_bubble", 212, 29, 1);
            /* centered in the space the bubble's picture leaves for it: it ran over the right edge and the line above */
            text_draw(&f_ui, 271 - text_w(&f_ui, "OK FUCK OFF", NULL) / 2, Y_OFF + 108, "OK FUCK OFF", NULL, (SDL_Color){0xff, 0x7c, 0xc0, 255}, 255);
        }
        PROMPTS("cross", "OK");
        if (pressed[B_OK] || pressed[B_BACK]) { tracker_popup = 0; seen_tip = 1; persist_save(); }
        return;
    }
    if (tracker_msg && msg_more) PROMPTS("dpad_ud", "Scroll", "dpad_lr", "Page", "circle", "Back");
    else if (tracker_msg) PROMPTS("circle", "Back");
    else if (!nrows) PROMPTS("select", "Hint", "circle", "Back"); /* The Flip Side's phone before the first ending */
    else if (nseen < nend_total) PROMPTS("select", "Hint", "cross", "Open", "circle", "Back");
    else PROMPTS("cross", "Open", "circle", "Back");
    if (pressed[B_SELECT] && nseen < nend_total && !tracker_msg) tracker_popup = 1; /* the original shows the tip when hovering "0/1" */
    if (pressed[B_BACK] || pressed[B_START]) {
        if (tracker_msg) { tracker_msg = NULL; sfx("Phone_button"); sub_scroll = 0; }
        else { sfx("Phone_close"); set_state(ST_MAIN); sub_sel = 5; }
        return;
    }
    if (pressed[B_OK] && !tracker_msg && nrows) {
        sfx("Phone_button");
        const char *scene = rows[sub_sel].scene; /* before set_state, which resets sub_sel */
        if (scene) { snd_stop(S_BGM, 1.5f); release_menu_gui(); set_state(ST_GAME); start_scene_at(scene, 0); return; }
        tracker_msg = rows[sub_sel].msg;
        sub_scroll = 0;
    }
}

/* ---------------------------------------------------------------- main menu */
static const char *MM[] = {"newgame", "continue", "options", "about", "exit"};
static Video nm_vid;
/* the later games' title screens: main_menu_bg is a 30 s (The Flip Side: 60 s) looping movie (video/bg_living), main_menu.png its first frame */
static Video mm_vid; static int mm_vid_failed; static double mm_vid_t0;
static void mm_video_close(void) { if (mm_vid.open) video_close(&mm_vid); }
static void later_menu_bg(void) {
    /* the save data copy (sd_pump) waits while the hardware decoder is in use, and this video would hold it for as long
       as the title is up: let a pending copy finish first (about a second), showing the video's first frame */
    if (!mm_vid.open && !mm_vid_failed && !sd_pending()) {
        if (video_open(&mm_vid, "bg_living.webm", 1) != 0) mm_vid_failed = 1;
        else { mm_vid_t0 = now_s(); logq_("title video started\n"); }
    }
    /* video_update keeps loop time relative to t_start (it adds one loop's length on each rewind): without
       subtracting it, every frame after the first loop tried to decode the gap again (up to 600 frames) */
    if (mm_vid.open) { video_update(&mm_vid, now_s() - mm_vid_t0 - mm_vid.t_start); if (mm_vid.has_frame) { video_draw_full(&mm_vid, 1); return; } }
    gui_draw("main_menu", 0, 0, 1);
}
/* hovered: the hover bar slides in from the left under the button (from_left: xalign -1 -> x in 0.14 s, back in
   0.48 s on hide), its _ro image on top; Exit has no bar */
static void reup_menu_buttons(int selected) {
    static const float posy[4] = {428, 528, 628, 728}, xa_in[4] = {0.0f, -0.03f, -0.075f, -0.14f};
    static float xa[4] = {-1, -1, -1, -1}; static double last;
    double now = now_s(); float dt = last > 0 && now - last < 0.25 ? (float)(now - last) : 0; last = now;
    for (int i = 0; i < 5; i++) gui_draw(MM[i], 0, 0, 1);
    Gui *bar = gui_get("hover_bar");
    for (int i = 0; i < 4; i++) {
        float target = i == selected ? xa_in[i] : -1.0f, speed = i == selected ? (1 + xa_in[i]) / 0.14f : 1 / 0.48f;
        if (xa[i] < target) { xa[i] += speed * dt; if (xa[i] > target) xa[i] = target; }
        else if (xa[i] > target) { xa[i] -= speed * dt; if (xa[i] < target) xa[i] = target; }
        if (xa[i] > -0.999f && bar->te) {
            SDL_SetTextureAlphaMod(bar->te->tex, 255);
            SDL_FRect d = {xa[i] * (480 - bar->w), posy[i] * VS - bar->h / 2.0f + Y_OFF, (float)bar->w, (float)bar->h};
            SDL_RenderCopyF(ren, bar->te->tex, NULL, &d);
        }
    }
    if (selected >= 0 && selected < 5) { char nm[32]; snprintf(nm, sizeof nm, "%s_selected", MM[selected]); gui_draw(nm, 0, 0, 1); }
}
/* The Flip Side's: free-standing buttons, the hovered one shaking (jitter) over a cloud of sparkles (60 frames at 0.03 s,
   here every second one, 15 to a sheet: tools/assets.py) that fades in over 0.2 s and out over 1 s; the logo pulses */
static void flip_menu(int selected) {
    static const short pos[5][2] = {{520, 140}, {1000, 140}, {1250, 480}, {300, 480}, {790, 850}}; /* in MM order */
    static float al[5]; static double last;
    double now = now_s(); float dt = last > 0 && now - last < 0.25 ? (float)(now - last) : 0; last = now;
    int fr = (int)fmod(st_time() / 0.06, 30);
    for (int i = 0; i < 5; i++) {
        al[i] += i == selected ? dt / 0.2f : -dt; al[i] = al[i] < 0 ? 0 : al[i] > 1 ? 1 : al[i];
        Gui *g = al[i] > 0 ? gui_get(fr < 15 ? "sparkle_0" : "sparkle_1") : NULL;
        if (!g || !g->te) continue;
        SDL_Rect src = {fr % 15 % 3 * 140, fr % 15 / 3 * 88, 140, 88};
        SDL_FRect d = {(pos[i][0] - 82) * VS, (pos[i][1] - 132) * VS + Y_OFF, 140, 88};
        SDL_SetTextureAlphaMod(g->te->tex, (Uint8)(al[i] * 255));
        SDL_RenderCopyF(ren, g->te->tex, &src, &d);
    }
    { /* zoom_pulse */
        static const float key[7][2] = {{0, .16f}, {.2f, .165f}, {2.2f, .16f}, {2.4f, .17f}, {4.4f, .16f}, {4.58f, .18f}, {6.98f, .16f}};
        float t = (float)fmod(st_time(), 6.98), z = .16f;
        for (int k = 0; k < 6; k++) if (t >= key[k][0]) z = key[k][1] + (key[k + 1][1] - key[k][1]) * (t - key[k][0]) / (key[k + 1][0] - key[k][0]);
        Gui *g = gui_get("logo");
        float w = 5500 * z * VS, h = 3000 * z * VS;
        SDL_FRect d = {(480 - w) / 2, (270 - h) / 2 + Y_OFF, w, h};
        if (g->te) { SDL_SetTextureAlphaMod(g->te->tex, 255); SDL_RenderCopyF(ren, g->te->tex, NULL, &d); }
    }
    for (int i = 0; i < 5; i++) {
        if (i != selected) { gui_draw(MM[i], 0, 0, 1); continue; }
        float j = (float)fmod(now, 0.08); /* 0 -> 1 -> -1 -> 0, twice the original's reach (a quarter pixel here) */
        j = j < .02f ? j / .02f : j < .06f ? 1 - (j - .02f) / .02f : (j - .08f) / .02f;
        char nm[32]; snprintf(nm, sizeof nm, "%s_selected", MM[i]); gui_draw(nm, j / 2, j / 2, 1);
    }
}
/* where the d-pad goes from each button (MM order, 5 = the phone): up, down, left, right as laid out on the screen */
static int flip_menu_move(int from) {
    static const signed char go[6][4] = {{4, 3, 3, 1}, {5, 2, 0, 2}, {1, 5, 3, 5}, {0, 4, 3, 2}, {3, 0, 3, 5}, {2, 1, 4, 5}};
    static const signed char at[6][2] = {{1, 0}, {3, 0}, {4, 1}, {0, 1}, {2, 2}, {5, 2}}; /* column, row */
    int d = pressed[B_UP] ? 0 : pressed[B_DOWN] ? 1 : pressed[B_LEFT] ? 2 : pressed[B_RIGHT] ? 3 : -1;
    if (d < 0 || from < 0 || from > 5) return from;
    int to = go[from][d], ahead = d < 2 ? at[to][1] - at[from][1] : at[to][0] - at[from][0];
    return repeated[B_UP + d] && (d & 1 ? ahead < 0 : ahead > 0) ? from : to; /* held: not round to the other side */
}
/* The first two games: a list, Go Outside (left of it in the first game, below it in the Re-Up) and the phone at the
 * bottom right. Up and down go through all of them; left and right go where things are, and back to the entry they left */
static int list_menu_move(int from, int has_phone) {
    static int col; /* the entry last chosen in the left column */
    if (from < (reup ? 5 : 4)) col = from;
    int to = menu_step(from, 5 + has_phone, B_UP, B_DOWN);
    if (to != from) return to;
    if (pressed[B_LEFT]) return from == 5 ? col : !reup && from < 4 ? 4 : from;
    if (pressed[B_RIGHT]) return from == 4 && !reup ? col : has_phone ? 5 : from;
    return from;
}
/* the phone's pictures (1.6 MB unpacked), read ahead while the title screen is up: opening it took 0.3 s */
static void phone_ahead(void) {
    static double asked; if (asked == state_t0 || st_time() < 1.5) return;
    asked = state_t0;
    if (heap_left() < 8L << 20) return;
    pf_cap = 3u << 20;
    const char *names[] = {"et_pda", "et_base", "et_overlay", "et_faceplate", "et_highlight", "et_back", "et_scroll", "et_bubble"};
    for (int i = 0; i < 8; i++) for (int k = 0; k < ngui; k++) if (!strcmp(gui[k].name, names[i]) && !gui[k].te) {
        char p[512]; snprintf(p, sizeof p, "%s/gui/%s.c9t", g_assets, names[i]); pf_queue(p);
    }
}
static void main_frame(void) {
    if (nm_pending) { /* "new message" animation, pre-composited over the menu (tools/assets.py conv_newmessage) */
        if (!nm_vid.open) { mm_video_close(); /* one hardware stream at a time */ if (video_open(&nm_vid, "newmessage.webm", 0) != 0) { nm_pending = 0; return; } state_t0 = now_s(); }
        video_update(&nm_vid, st_time());
        video_draw_full(&nm_vid, 1);
        PROMPTS("cross", "Skip");
        if (nm_vid.ended || pressed[B_OK] || pressed[B_START]) { video_close(&nm_vid); nm_pending = 0; state_t0 = now_s(); }
        return;
    }
    if (reup || flip) later_menu_bg(); else gui_draw("main_menu", 0, 0, 1);
    static int ng_confirm; static double ng_opened; /* New Game over a game in progress: ask first */
    if (ng_opened != state_t0) { ng_opened = state_t0; ng_confirm = 0; }
    int has_phone = flip || nseen > 0; /* The Flip Side shows it from the start */
    if (has_phone) phone_ahead();
    if (!ng_confirm) {
        int to = flip ? flip_menu_move(sub_sel) : list_menu_move(sub_sel, has_phone);
        if (to != sub_sel) { sub_sel = to; sfx("MainMenuRollover"); }
    }
    if (reup) reup_menu_buttons(sub_sel);
    else if (flip) flip_menu(sub_sel);
    else for (int i = 0; i < 5; i++) {
        char nm[32]; snprintf(nm, sizeof nm, "%s%s", MM[i], i == sub_sel ? "_selected" : "");
        gui_draw(nm, 0, 0, 1);
    }
    if (has_phone) {
        /* text_access: xalign .925 yalign .9 (The Flip Side: .96, .925, 200x200 with wide margins), idle_rotate 0..3 deg (2 s period) */
        Gui *g = gui_get("text_access");
        float ph = (float)fmod(st_time(), 2.0); float rot = ph < 1 ? 3 * ph : 3 * (2 - ph);
        SDL_FRect d = {(480 - g->w) * 0.925f, (270 - g->h) * 0.9f + Y_OFF, (float)g->w, (float)g->h};
        if (flip) { d.x = (480 - 50) * 0.96f + g->x; d.y = (270 - 50) * 0.925f + g->y + Y_OFF; }
        if (sub_sel == 5) { /* chosen: larger, on a lit plate (a one-pixel frame was all but invisible on the Re-Up's yellow) */
            float grow = 0.06f, pulse = (float)(0.5 + 0.5 * sin(st_time() * 5));
            d.x -= d.w * grow; d.y -= d.h * grow; d.w *= 1 + 2 * grow; d.h *= 1 + 2 * grow;
            int x = (int)d.x - 4, y = (int)d.y - 3, w = (int)d.w + 9, h = (int)d.h + 7;
            fill(x - 1, y - 1, w + 2, h + 2, 0, 0, 0, 150);
            fill(x, y, w, h, 0x66, 0xc1, 0xe0, (Uint8)(200 + 55 * pulse));
            fill(x + 2, y + 2, w - 4, h - 4, 0x10, 0x20, 0x28, 255);
        }
        if (g->te) {
            SDL_SetTextureAlphaMod(g->te->tex, 255);
            if (sub_sel == 5) SDL_SetTextureColorMod(g->te->tex, 255, 255, 255); else SDL_SetTextureColorMod(g->te->tex, 225, 225, 225);
            SDL_RenderCopyExF(ren, g->te->tex, NULL, &d, rot, NULL, SDL_FLIP_NONE);
            SDL_SetTextureColorMod(g->te->tex, 255, 255, 255);
        }
        if (new_ending && fmod(st_time(), 0.8) < 0.5) fill((int)(d.x + d.w - 8), (int)d.y - 2, 9, 9, 0xff, 0x3b, 0x9a, 255);
    }
    /* main_logo_transform: xalign .7 yalign .3, 696x474 <-> 754x513 (easein .35, linear 1.5, repeat) */
    if (!reup && !flip) {
        float ph = (float)fmod(st_time(), 1.85), s;
        if (ph < 0.35f) s = 1.2f + 0.1f * ease_in(ph / 0.35f);
        else s = 1.3f - 0.1f * ((ph - 0.35f) / 1.5f);
        float w = 580 * s * VS, h = 395 * s * VS;
        Gui *g = gui_get("logo");
        SDL_FRect d = {480 * 0.7f - w / 2, 270 * 0.3f - h / 2 + Y_OFF, w, h};
        if (g->te) { SDL_SetTextureAlphaMod(g->te->tex, 255); SDL_RenderCopyF(ren, g->te->tex, NULL, &d); }
    }
    if (ng_confirm) {
        fill(0, 0, 480, 272, 0, 0, 0, 110);
        int bx = 90, by = Y_OFF + 92, bw = 300, bh = 70;
        fill(bx, by, bw, bh, 0x12, 0x12, 0x16, 240); fill(bx, by, bw, 2, 0x66, 0xc1, 0xe0, 255);
        const char *q = "Start a new game?";
        text_draw(&f_ui, 240 - text_w(&f_ui, q, NULL) / 2, by + 12, q, NULL, C_WHITE, 255);
        const char *l1 = "After the opening, Resume continues the new game.", *l2 = "Your save slots are kept.";
        text_draw(&f_small, 240 - text_w(&f_small, l1, NULL) / 2, by + 34, l1, NULL, (SDL_Color){0xc8, 0xc8, 0xc8, 255}, 255);
        text_draw(&f_small, 240 - text_w(&f_small, l2, NULL) / 2, by + 48, l2, NULL, (SDL_Color){0xc8, 0xc8, 0xc8, 255}, 255);
        PROMPTS("cross", "Start", "circle", "Cancel");
        if (pressed[B_OK]) { ng_confirm = 0; sfx("MainMenuPress"); new_game(); }
        else if (pressed[B_BACK] || pressed[B_START]) { ng_confirm = 0; sfx("MainMenuRollover"); }
        return;
    }
    if (flip) prompts_x = 408;
    if (slots[0].used) {
        if (sub_sel == 5) PROMPTS("cross", "Open", "triangle", "Resume"); else PROMPTS("cross", "Select", "triangle", "Resume");
        prompts_x = 470;
        if (pressed[B_TRI]) { sfx("MainMenuPress"); if (new_ending) { new_ending = 0; persist_save(); } load_slot(0); return; }
    } else { if (sub_sel == 5) PROMPTS("cross", "Open"); else PROMPTS("cross", "Select"); prompts_x = 470; }
    if (pressed[B_OK] || pressed[B_START]) {
        sfx(sub_sel == 5 ? "Phone_slide" : "MainMenuPress");
        if (sub_sel != 5 && new_ending) { new_ending = 0; persist_save(); }
        switch (sub_sel) {
        case 0: if (slots[0].used) ng_confirm = 1; else new_game(); break;
        case 1: slots_from_pause = 0; set_state(ST_LOAD); break;
        case 2: pause_return_state = ST_MAIN; set_state(ST_OPTIONS); break;
        case 3: set_state(ST_ABOUT); break;
        case 4: set_state(ST_QUIT); break;
        case 5: new_ending = 0; persist_save(); tracker_msg = NULL; tracker_popup = !seen_tip; set_state(ST_TRACKER); break;
        }
    }
}

/* ---------------------------------------------------------------- splash */
static int splash_first; /* WCsplash is playing */
static void splash_frame(void) {
    double t = st_time();
    if (!splash.open) {
        /* the later games' splash screen plays WCsplash first (4 s) */
        static int first_done;
        if (!first_done) {
            first_done = 1;
            if ((reup || flip) && video_open(&splash, "wcsplash.webm", 0) == 0) { clock_run = 0; splash_first = 1; if (splash.has_audio) snd_play(S_MOV, "video/wcsplash.mp3", 0, 0); state_t0 = now_s(); return; }
        }
        if (video_open(&splash, "logosplash.webm", 0) != 0) { go_main_menu(); return; }
        clock_run = 0;
        if (splash.has_audio) snd_play(S_MOV, "video/logosplash.mp3", 0, 0);
        state_t0 = now_s(); t = 0;
    }
    video_update(&splash, t);
    SDL_SetRenderDrawColor(ren, 0, 0, 0, 255); SDL_RenderClear(ren);
    video_draw_full(&splash, 1);
    PROMPTS("cross", "Skip");
    if (splash.ended || pressed[B_OK] || pressed[B_START]) {
        snd_stop(S_MOV, 0); video_close(&splash);
        if (splash_first) splash_first = 0; else go_main_menu(); /* on to logosplash, or done */
    }
}

/* ================================================================ tests */
/* every scene: load timeline + textures, report time and texture memory; PSP heap stats when available */
static void scene_test(void) {
    char p[512]; snprintf(p, sizeof p, "%s/tl/menus.txt", g_assets);
    FILE *f = fopen(p, "r");
    char line[256]; char labels[200][64]; int nl = 0;
    /* collect labels from NEXT/OPT targets plus start: walk the graph breadth-first */
    snprintf(labels[nl++], 64, "start");
    for (int i = 0; i < nl && nl < 200; i++) {
        snprintf(p, sizeof p, "%s/tl/%s.tl", g_assets, labels[i]);
        VText t; if (vt_open(&t, p)) continue;
        char kind[16], target[160];
        while (vt_gets(line, sizeof line, &t)) if (sscanf(line, "NEXT %15s %159s", kind, target) == 2) {
            if (!strcmp(kind, "jump") || !strcmp(kind, "alt") || !strcmp(kind, "screen")) {
                for (char *tg = strtok(target, ","); tg; tg = strtok(NULL, ",")) {
                    if (!strcmp(kind, "screen") && tg == target) continue; /* the screen's name */
                    int dup = 0; for (int k = 0; k < nl; k++) dup |= !strcmp(labels[k], tg); if (!dup && nl < 199) snprintf(labels[nl++], 64, "%s", tg);
                }
            }
            else if (!strcmp(kind, "menu") && f) {
                rewind(f); int in = 0;
                while (fgets(line, sizeof line, f)) {
                    line[strcspn(line, "\r\n")] = 0;
                    if (!strncmp(line, "MENU ", 5)) { in = !strcmp(line + 5, target); continue; }
                    char tg[64];
                    if (in && sscanf(line, "OPT %63s", tg) == 1) { int dup = 0; for (int k = 0; k < nl; k++) dup |= !strcmp(labels[k], tg); if (!dup && nl < 200) snprintf(labels[nl++], 64, "%s", tg); }
                }
            }
        }
        vt_close(&t);
    }
    if (f) fclose(f);
    if (flip) for (int i = 997; i <= 999 && nl < 200; i++) snprintf(labels[nl++], 64, "scene_S0%d", i);
    else snprintf(labels[nl++], 64, "scene_0999");
    double worst = 0; char worst_l[64] = "";
    for (int i = 0; i < nl; i++) {
        if (scene_load(labels[i]) != 0) { logf_("SCENETEST FAIL %s\n", labels[i]); continue; }
        for (int k = 0; k < S.nimg; k++) if (!S.img[k].solid && !S.img[k].movie && !S.img[k].te) logf_("SCENETEST missing image in %s (img %d)\n", labels[i], k);
        if (strcmp(S.vo, "-")) { char ap[512]; asset_path(ap, sizeof ap, S.vo); if (!file_exists(ap)) logf_("SCENETEST missing vo %s\n", ap); }
        for (int k = 0; k < S.namb; k++) if (S.amb[k].play) { char ap[512]; asset_path(ap, sizeof ap, S.amb[k].file); if (!file_exists(ap)) logf_("SCENETEST missing amb %s\n", ap); }
        /* draw a few frames through the scene to exercise rendering */
        for (float t = 0; t < S.length; t += S.length / 4) { SDL_SetRenderDrawColor(ren, 0, 0, 0, 255); SDL_RenderClear(ren); draw_scene(t); SDL_RenderPresent(ren); }
        if (last_load_ms > worst) { worst = last_load_ms; snprintf(worst_l, sizeof worst_l, "%s", labels[i]); }
    }
#ifdef __PSP__
    struct mallinfo mi = mallinfo();
    logf_("SCENETEST heap: arena %d KB, in use %d KB, free %d KB; max free block %d KB\n", mi.arena / 1024, mi.uordblks / 1024,
          mi.fordblks / 1024, (int)(sceKernelMaxFreeMemSize() / 1024));
#endif
    logf_("SCENETEST DONE %d scenes, slowest load %.0f ms (%s), texture peak %ld KB\n", nl, worst, worst_l, tex_bytes_peak / 1024);
}

/* screenshot of the presented frame (after SDL_RenderPresent on PSP: read the display framebuffer) */
static void take_shot(const char *name) {
    char out[128]; snprintf(out, sizeof out, "shot_%s.png", name);
    static unsigned char px[SCREEN_W * SCREEN_H * 4];
#ifdef __PSP__
    void *top; int bw, fmt;
    sceDisplayWaitVblankStart();
    sceDisplayGetFrameBuf(&top, &bw, &fmt, PSP_DISPLAY_SETBUF_IMMEDIATE);
    unsigned char *vram = (unsigned char *)((unsigned)top | 0x40000000); /* uncached */
    for (int y = 0; y < SCREEN_H; y++) for (int x = 0; x < SCREEN_W; x++) {
        unsigned char *d = px + (y * SCREEN_W + x) * 4;
        if (fmt == PSP_DISPLAY_PIXEL_FORMAT_8888) { memcpy(d, vram + (y * bw + x) * 4, 4); }
        else { unsigned v = ((unsigned short *)vram)[y * bw + x];
               d[0] = (v & 31) << 3; d[1] = ((v >> 5) & 63) << 2; d[2] = ((v >> 11) & 31) << 3; /* 565, R low */ }
        d[3] = 255;
    }
#else
    int ow, oh; SDL_GetRendererOutputSize(ren, &ow, &oh);
    unsigned char *full = malloc((size_t)ow * oh * 4);
    SDL_RenderReadPixels(ren, NULL, SDL_PIXELFORMAT_ABGR8888, full, ow * 4);
    for (int y = 0; y < SCREEN_H; y++) for (int x = 0; x < SCREEN_W; x++)
        memcpy(px + (y * SCREEN_W + x) * 4, full + ((size_t)(y * oh / SCREEN_H) * ow + (x * ow / SCREEN_W)) * 4, 4);
    free(full);
#endif
    stbi_write_png(out, SCREEN_W, SCREEN_H, 4, px, SCREEN_W * 4);
    logf_("SHOT %s\n", out);
}

/* ================================================================ main */
static void game_txt_load(void) {
    char p[600]; snprintf(p, sizeof p, "%s/game.txt", g_assets);
    FILE *f = fopen(p, "r"); if (!f) return;
    char line[128];
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        int ok = 1; for (const char *c = line; *c; c++) ok &= (unsigned char)*c >= 32; /* text only */
        if (!ok) continue;
        if (!strncmp(line, "profile ", 8)) snprintf(g_profile, sizeof g_profile, "%s", line + 8);
        else if (!strncmp(line, "id ", 3)) { /* a save data folder name: A-Z 0-9 only */
            int good = line[3] != 0 && strlen(line + 3) <= 12; /* SceUtilitySavedataParam.gameName is char[13] */
            for (const char *c = line + 3; *c; c++) good &= isupper((unsigned char)*c) || isdigit((unsigned char)*c);
            if (good) snprintf(g_game_id, sizeof g_game_id, "%s", line + 3);
        } else if (!strncmp(line, "title ", 6)) snprintf(g_title, sizeof g_title, "%s", line + 6);
    }
    fclose(f);
    reup = !strcmp(g_profile, "reup");
    flip = !strcmp(g_profile, "flip");
}

int main(int argc, char **argv) {
    const char *label = NULL, *shots = NULL;
    int scenetest = 0, jumptest = 0, part = 0, parts = 1;
#ifdef __PSP__
    scePowerSetClockFrequency(333, 333, 166);
    snprintf(g_assets, sizeof g_assets, ".");
    dev_init();
    remove("player.old.log"); rename("player.log", "player.old.log"); /* a crash can still be read after the next start */
    log_on = 1;
    log_mx = SDL_CreateMutex();
    logf_("start (%s, firmware %08x)\n", g_dev, (unsigned)sceKernelDevkitVersion());
    { /* heap size: the biggest block malloc can hand out before anything is loaded (about 21 MB on a PSP-1000) */
        size_t lo = 0, hi = 64u << 20;
        while (hi - lo > 64 * 1024) { size_t m = (lo + hi) / 2; void *p = malloc(m); if (p) { free(p); lo = m; } else hi = m; }
        struct mallinfo mi = mallinfo(); heap_total = lo + (size_t)mi.uordblks;
        logf_("heap: %u KB free at start\n", (unsigned)(lo / 1024));
    }
    sceCtrlSetSamplingCycle(0);
    sceCtrlSetSamplingMode(PSP_CTRL_MODE_ANALOG);
    { int v = PSP_UTILITY_ACCEPT_CROSS; if (sceUtilityGetSystemParamInt(PSP_SYSTEMPARAM_ID_INT_UNKNOWN, &v) == 0) ok_circle = v == PSP_UTILITY_ACCEPT_CIRCLE; }
    scenetest = file_exists("scenetest");
    script_f = fopen("inputscript.txt", "r");
    if (file_exists("autostart.txt")) { static char l[64]; FILE *a = fopen("autostart.txt", "r"); if (fscanf(a, "%63s", l) == 1) label = l; fclose(a); }
    (void)argc; (void)argv; (void)part; (void)parts;
#else
    snprintf(g_assets, sizeof g_assets, "%s", argc > 1 ? argv[1] : "build/assets");
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "--shots") && i + 1 < argc) shots = argv[++i];
        else if (!strcmp(argv[i], "--scenetest")) scenetest = 1;
        else if (!strcmp(argv[i], "--jumptest")) jumptest = 1;
        else if (!strcmp(argv[i], "--part") && i + 1 < argc) sscanf(argv[++i], "%d/%d", &part, &parts); /* of the jump test: 0/4 to 3/4 can run at once */
        else if (!strcmp(argv[i], "--script") && i + 1 < argc) script_f = fopen(argv[++i], "r");
        else label = argv[i];
    }
#endif
    game_txt_load();
    logf_("game: %s (%s, save data %sDATA)\n", g_title, g_profile, g_game_id);
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO) < 0) die("SDL_Init: %s\n", SDL_GetError());
    mpg123_init();
    int scale = 1;
#ifndef __PSP__
    scale = (shots || scenetest) ? 1 : 2;
#endif
    SDL_Window *win = SDL_CreateWindow(g_title, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, SCREEN_W * scale, SCREEN_H * scale,
                                       (shots || scenetest) ? SDL_WINDOW_HIDDEN : 0);
    ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED | ((shots || scenetest) ? 0 : SDL_RENDERER_PRESENTVSYNC));
    SDL_RenderSetLogicalSize(ren, SCREEN_W, SCREEN_H);
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "1");
    SDL_RendererInfo ri; SDL_GetRendererInfo(ren, &ri);
    for (Uint32 i = 0; i < ri.num_texture_formats; i++) if (ri.texture_formats[i] == SDL_PIXELFORMAT_BGR565) fmt565 = SDL_PIXELFORMAT_BGR565;
    for (Uint32 i = 0; i < ri.num_texture_formats; i++) if (ri.texture_formats[i] == SDL_PIXELFORMAT_RGB565) fmt565 = SDL_PIXELFORMAT_RGB565;
    logf_("renderer %s, 565 format %s\n", ri.name, SDL_GetPixelFormatName(fmt565));
#ifdef __PSP__
    avc_log = logf_;
    hw_guard_init();
    power_init();
    die_cleanup = die_release_video;
#endif
    yuv_lut_init();

    pak_init();
    crops_load(); gui_manifest();
    font_load(&f_dlg_s[0], "dialogue"); font_load(&f_dlg_s[1], "dialogue_1"); font_load(&f_dlg_s[2], "dialogue_2");
    font_load(&f_choice_s[0], "choice"); font_load(&f_choice_s[1], "choice_1"); font_load(&f_choice_s[2], "choice_2");
    font_load(&f_name, "name");
    font_load(&f_ui, "ui"); font_load(&f_small, "ui_small"); font_load(&f_text, "texting"); font_load(&f_joy, "joystix");
    if (reup || flip) { font_load(&f_cs_s[0], "cs"); font_load(&f_cs_s[1], "cs_1"); font_load(&f_cs_s[2], "cs_2"); }
    else f_cs_s[0] = f_cs_s[1] = f_cs_s[2] = f_dlg_s[0]; /* never used: only the later games have SUBC lines */
    { /* the say and choice boxes stay loaded; without them no scene can be shown, so say what is missing */
        const char *keep[] = {"textbox", "choice_window"};
        for (int i = 0; i < 2; i++) {
            Gui *g = gui_get(keep[i]);
            if (!g || !g->te) die("gui/%s.c9t is missing or damaged: copy the game files to the memory stick again\n", keep[i]);
            g->te->keep = 1;
        }
    }
#ifdef __PSP__
    sd_icon_load(argc > 0 && argv[0] && strstr(argv[0], "EBOOT") ? argv[0] : "EBOOT.PBP");
#endif
    sd_restore();
    persist_load(); slots_load(); endings_load(); endings_check(); menus_load();
    pf_init();
    {
        char p[512]; snprintf(p, sizeof p, "%s/about.txt", g_assets);
        FILE *f = fopen(p, "rb");
        if (f) {
            fseek(f, 0, SEEK_END); long n = ftell(f); rewind(f);
            if (n > 0 && (about_txt = malloc((size_t)n + 1))) about_txt[fread(about_txt, 1, (size_t)n, f)] = 0;
            if (about_txt) { char *w = about_txt; for (char *r = about_txt; *r; r++) if (*r != 13) *w++ = *r; *w = 0; } /* CRLF from a Windows conversion */
            fclose(f);
        }
    }

    if (shots) {
        /* deterministic render of given timestamps -> PNG (for comparison with Ren'Py reference frames) */
        if (scene_load(label ? label : "scene_0002") != 0) return 1;
        SDL_Texture *target = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_TARGET, SCREEN_W, SCREEN_H);
        char buf[1024]; snprintf(buf, sizeof buf, "%s", shots);
        for (char *tok = strtok(buf, ","); tok; tok = strtok(NULL, ",")) {
            float t = (float)atof(tok);
            SDL_SetRenderTarget(ren, target);
            SDL_SetRenderDrawColor(ren, 0, 0, 0, 255); SDL_RenderClear(ren);
            for (int i = 0; i < S.nvid; i++) { /* movies: show the frame for t */
                float first = 1e9f;
                for (int k = 0; k < S.nobj; k++) if (S.obj[k].img == S.vid_img[i] && S.obj[k].t_show < first) first = S.obj[k].t_show;
                if (t >= first) video_update(&S.vid[i], t - first);
            }
            draw_scene(t);
            static unsigned char px[SCREEN_W * SCREEN_H * 4];
            SDL_RenderReadPixels(ren, NULL, SDL_PIXELFORMAT_ABGR8888, px, SCREEN_W * 4);
            char out[256]; snprintf(out, sizeof out, "shot_%s_%07.3f.png", S.label, t);
#ifndef __PSP__
            stbi_write_png(out, SCREEN_W, SCREEN_H, 4, px, SCREEN_W * 4);
#endif
            logf_("wrote %s\n", out);
        }
        SDL_Quit();
        return 0;
    }

    if (audio_open() != 0) die("audio: %s\n", SDL_GetError());

    if (scenetest) { scene_test(); SDL_Quit();
#ifdef __PSP__
        sceKernelExitGame();
#endif
        return 0; }

#ifndef __PSP__
    if (jumptest) {
        /* every scene from just before its end, through the real game_frame: does it land where its NEXT says? */
        /* the labels: every tl/<label>.tl in data.pak (converter 1.1+) and any loose files */
        static char labs[1024][64]; int nlab = 0;
        for (int i = 0; i < npak && nlab < 1024; i++) {
            size_t n = strlen(pak[i].name);
            if (!strncmp(pak[i].name, "tl/", 3) && n > 6 && !strcmp(pak[i].name + n - 3, ".tl"))
                snprintf(labs[nlab++], 64, "%.*s", (int)(n - 6), pak[i].name + 3);
        }
        DIR *d; struct dirent *de; char p[512]; snprintf(p, sizeof p, "%s/tl", g_assets);
        if ((d = opendir(p))) {
            while ((de = readdir(d)) && nlab < 1024) {
                size_t n = strlen(de->d_name);
                if (n < 4 || strcmp(de->d_name + n - 3, ".tl")) continue;
                int dup = 0; for (int k = 0; k < nlab; k++) dup |= !strncmp(labs[k], de->d_name, n - 3) && !labs[k][n - 3];
                if (!dup) snprintf(labs[nlab++], 64, "%.*s", (int)(n - 3), de->d_name);
            }
            closedir(d);
        }
        if (!nlab) die("no timelines\n");
        int ok = 0, bad = 0;
        for (int li = part; li < nlab; li += parts > 0 ? parts : 1) {
            char lab[64]; snprintf(lab, sizeof lab, "%s", labs[li]);
            set_state(ST_GAME); start_scene_at(lab, 0);
            if (strcmp(S.label, lab)) { logf_("JUMPTEST FAIL %s: did not load\n", lab); bad++; continue; }
            char kind[16], nxt[sizeof S.next]; snprintf(kind, sizeof kind, "%s", S.next_kind); snprintf(nxt, sizeof nxt, "%s", S.next);
            char expect[64]; expect[0] = 0;
            if (!strcmp(kind, "alt")) { next_target(nxt, sizeof nxt, 0); snprintf(kind, sizeof kind, "jump"); }
            if (!strcmp(kind, "screen")) { char *c = strchr(nxt, ','); memmove(nxt, c ? c + 1 : nxt, strlen(c ? c + 1 : nxt) + 1); snprintf(kind, sizeof kind, "jump"); }
            start_scene_at(lab, S.length > 0.3f ? S.length - 0.3f : 0);
            double t0 = now_s(); int pressed_choice = 0;
            while (now_s() - t0 < 4) {
                input_poll(); memset(pressed, 0, sizeof pressed);
                if (menu_open && nopts > 0 && !pressed_choice && now_s() - menu_t0 > 0.5) { snprintf(expect, sizeof expect, "%s", opts[0].target); pressed[B_OK] = 1; pressed_choice = 1; }
                if (state == ST_GAME) game_frame(); else break;
                SDL_RenderPresent(ren);
                if (state == ST_GAME && strcmp(S.label, lab)) break;
            }
            const char *want = !strcmp(kind, "jump") ? nxt : !strcmp(kind, "menu") ? expect : NULL;
            int good = want ? (state == ST_GAME && !strcmp(S.label, want)) : state == ST_MAIN;
            if (good) ok++; else { bad++; logf_("JUMPTEST FAIL %s (%s %s): ended in state %d scene '%s'\n", lab, kind, nxt, state, S.label); }
        }
        logf_("JUMPTEST DONE %d ok, %d failed\n", ok, bad);
        SDL_Quit(); return bad != 0;
    }
#endif
    if (label) { set_state(ST_GAME); start_scene_at(label, 0); }

    double perf_t0 = now_s(), perf_last = 0, perf_sum = 0, perf_worst = 0, perf_work = 0; int perf_n = 0;
    while (!quit_req && state != ST_QUIT) {
#ifdef __PSP__
        power_poll();
        if (wake_pause && state != ST_GAME) wake_pause = 0; /* woke outside a scene: nothing to pause */
        { /* keep the screen lit while a scene plays on its own, as UMD video does: long voiced lines need no button
             presses, and the PSP dimmed (then slept) mid-scene. Only then: on choices, menus and pause the console's
             own backlight and sleep timers count as usual. */
            static double tick_at;
            if (state == ST_GAME && clock_run && !game_paused && !menu_open && now_s() >= tick_at) {
                scePowerTick(PSP_POWER_TICK_ALL); tick_at = now_s() + 1;
            }
        }
#endif
        { double s0 = now_s(); sd_pump(); double sd_ms = (now_s() - s0) * 1000; if (sd_ms > 100) logf_("slow: save data step %.0f ms\n", sd_ms); }
        input_poll();
        { int more = 0; for (int i = 0; i < S.nseek; i++) more |= !S.seek[i].done; snd_reap(more && state != ST_MAIN); }
        double f0 = now_s();
        SDL_SetRenderDrawColor(ren, 0, 0, 0, 255);
        SDL_RenderClear(ren);
        switch (state) {
        case ST_SPLASH: splash_frame(); break;
        case ST_MAIN: main_frame(); break;
        case ST_GAME: game_frame(); break;
        case ST_PAUSE: pause_frame(); break;
        case ST_SAVE: slots_frame(1); break;
        case ST_LOAD: slots_frame(0); break;
        case ST_OPTIONS: options_frame(); break;
        case ST_BACKLOG: backlog_frame(); break;
        case ST_ABOUT: about_frame(); break;
        case ST_TRACKER: tracker_frame(); break;
        }
        double work = now_s() - f0;
#ifndef __PSP__
        if (script_shot[0]) { take_shot(script_shot); script_shot[0] = 0; }
#endif
        SDL_RenderPresent(ren);
#ifdef __PSP__
        if (script_shot[0]) { take_shot(script_shot); script_shot[0] = 0; }
#endif
        /* perf log every 10 s: frame interval and CPU-side work per frame */
        double nw = now_s();
        if (perf_last > 0) {
            double dt = (nw - perf_last) * 1000; perf_sum += dt; if (dt > perf_worst) perf_worst = dt; perf_n++;
            if (dt > 500) logf_("slow: frame took %.0f ms (state %d, %s t=%.1f)\n", dt, state, S.label, state == ST_GAME ? scene_t() : 0.0);
        }
        perf_work += work * 1000; perf_last = nw;
        if (nw - perf_t0 >= 10 && perf_n) {
            logq_("perf state %d %s t=%.1f: %.1f fps, worst %.1f ms, work %.2f ms/frame, textures %ld KB%s\n", state,
                  state == ST_GAME ? S.label : "-", state == ST_GAME ? scene_t() : 0.0, 1000.0 / (perf_sum / perf_n), perf_worst,
                  perf_work / perf_n, tex_bytes_total / 1024, heap_note());
            perf_sum = perf_worst = perf_work = 0; perf_n = 0; perf_t0 = nw;
        }
    }
    autosave_now("exit"); /* HOME > Quit mid-scene: resume exactly here */
    persist_save(); save_wait();
#ifdef __PSP__
    /* exiting with the Media Engine decoder still set up crashed the console */
    if (hw_owner) video_close(hw_owner);
    sd_flush(5);
    avc_global_finish();
    hw_unmark();
    sleep_hold(0);
    log_flush();
#endif
    SDL_CloseAudioDevice(audio_dev);
    SDL_Quit();
#ifdef __PSP__
    sceKernelExitGame();
#endif
    return 0;
}
