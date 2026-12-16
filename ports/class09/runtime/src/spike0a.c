/* Phase 0a platform spike: SDL2 rendering + two mpg123 MP3 streams mixed by hand + baked bitmap fonts.
 * Same source builds for macOS (desktop) and PSP. Writes timing stats to spike0a.log.
 *
 * Desktop: ./spike0a <asset dir>          PSP: assets in ./spike0a/ next to EBOOT.PBP
 * Controls: Cross/Space = next line, Start/Esc = quit. Runs a 60 s benchmark then quits by itself.
 */
#include <SDL.h>
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#include "stb_image.h"
#ifndef __PSP__
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"
#endif
#include <mpg123.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdarg.h>

#ifdef __PSP__
#include <pspkernel.h>
#include <psppower.h>
#endif

#define SCREEN_W 480
#define SCREEN_H 272
#define Y_OFF 1 /* 480x270 art centred on 480x272 screen */
#define RATE 44100

static FILE *logf_;
static void logmsg(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    if (logf_) { va_start(ap, fmt); vfprintf(logf_, fmt, ap); va_end(ap); fflush(logf_); }
}

/* ---------------- audio: two MP3 streams, software mix ---------------- */
typedef struct {
    mpg123_handle *mh;
    int channels;
    int loop;
    float vol;
    int done;
} Stream;

static Stream vo, amb;
static Uint64 audio_cycles, audio_calls;

static int stream_open(Stream *s, const char *path, int loop, float vol) {
    int err;
    memset(s, 0, sizeof *s);
    s->mh = mpg123_new(NULL, &err);
    if (!s->mh) return -1;
    mpg123_format_none(s->mh);
    mpg123_format(s->mh, RATE, MPG123_MONO | MPG123_STEREO, MPG123_ENC_SIGNED_16);
    if (mpg123_open(s->mh, path) != MPG123_OK) { logmsg("mpg123_open %s failed\n", path); return -1; }
    long rate; int enc;
    mpg123_getformat(s->mh, &rate, &s->channels, &enc);
    s->loop = loop;
    s->vol = vol;
    return 0;
}

/* Decode up to `frames` stereo frames into out (interleaved s16), returns frames produced. */
static int stream_read(Stream *s, Sint16 *out, int frames) {
    static Sint16 tmp[4096 * 2];
    int got_total = 0;
    while (got_total < frames && !s->done) {
        int want = frames - got_total;
        if (want > 4096) want = 4096;
        size_t bytes = 0;
        int r = mpg123_read(s->mh, (unsigned char *)tmp, (size_t)want * s->channels * 2, &bytes);
        int got = (int)(bytes / (2 * s->channels));
        for (int i = 0; i < got; i++) {
            Sint16 l = tmp[i * s->channels], rr = s->channels == 2 ? tmp[i * 2 + 1] : l;
            out[(got_total + i) * 2] = l;
            out[(got_total + i) * 2 + 1] = rr;
        }
        got_total += got;
        if (r == MPG123_DONE || (r != MPG123_OK && r != MPG123_NEW_FORMAT && got == 0)) {
            if (s->loop) mpg123_seek(s->mh, 0, SEEK_SET);
            else s->done = 1;
        }
    }
    return got_total;
}

static volatile Sint64 vo_samples; /* playback clock: frames of vo consumed */

static void audio_cb(void *ud, Uint8 *stream, int len) {
    (void)ud;
    Uint64 t0 = SDL_GetPerformanceCounter();
    int frames = len / 4;
    static Sint16 a[8192 * 2], b[8192 * 2];
    if (frames > 8192) frames = 8192;
    int na = stream_read(&vo, a, frames);
    int nb = stream_read(&amb, b, frames);
    Sint16 *o = (Sint16 *)stream;
    for (int i = 0; i < frames * 2; i++) {
        float m = (i < na * 2 ? a[i] * vo.vol : 0) + (i < nb * 2 ? b[i] * amb.vol : 0);
        if (m > 32767) m = 32767;
        if (m < -32768) m = -32768;
        o[i] = (Sint16)m;
    }
    vo_samples += na;
    audio_cycles += SDL_GetPerformanceCounter() - t0;
    audio_calls++;
}


static SDL_Texture *tex_from_png(SDL_Renderer *r, const char *path) {
    int w, h, n;
    unsigned char *px = stbi_load(path, &w, &h, &n, 4);
    if (!px) return NULL;
    SDL_Texture *t = SDL_CreateTexture(r, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STATIC, w, h);
    if (t) { SDL_UpdateTexture(t, NULL, px, w * 4); SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND); }
    stbi_image_free(px);
    return t;
}

/* ---------------- bitmap fonts ---------------- */
typedef struct { int x, y, w, h, xo, yo, adv; } Glyph;
typedef struct { SDL_Texture *tex; Glyph g[256]; int line_h, ascent; } Font;

static int font_load(SDL_Renderer *r, Font *f, const char *dir, const char *name) {
    char p[512];
    memset(f, 0, sizeof *f);
    snprintf(p, sizeof p, "%s/%s.png", dir, name);
    f->tex = tex_from_png(r, p);
    if (!f->tex) { logmsg("font tex %s: %s\n", p, stbi_failure_reason()); return -1; }
    snprintf(p, sizeof p, "%s/%s.fnt", dir, name);
    FILE *fp = fopen(p, "r");
    if (!fp) return -1;
    fscanf(fp, "FONT %d %d", &f->line_h, &f->ascent);
    int cp; Glyph g;
    while (fscanf(fp, "%d %d %d %d %d %d %d %d", &cp, &g.x, &g.y, &g.w, &g.h, &g.xo, &g.yo, &g.adv) == 8)
        if (cp >= 0 && cp < 256) f->g[cp] = g;
    fclose(fp);
    return 0;
}

static int text_width(Font *f, const char *s, int n) {
    int w = 0;
    for (int i = 0; i < n; i++) w += f->g[(unsigned char)s[i]].adv;
    return w;
}

static void draw_text(SDL_Renderer *r, Font *f, int x, int y, const char *s, int n, SDL_Color c) {
    SDL_SetTextureColorMod(f->tex, c.r, c.g, c.b);
    for (int i = 0; i < n; i++) {
        Glyph *g = &f->g[(unsigned char)s[i]];
        if (g->w && g->h) {
            SDL_Rect src = {g->x, g->y, g->w, g->h}, dst = {x + g->xo, y + g->yo, g->w, g->h};
            SDL_RenderCopy(r, f->tex, &src, &dst);
        }
        x += g->adv;
    }
}

/* Word-wrap into box of width maxw, draw up to the first `chars` characters (typewriter). */
static void draw_wrapped(SDL_Renderer *r, Font *f, int x, int y, int maxw, const char *s, SDL_Color c) {
    int len = (int)strlen(s), start = 0, line = 0;
    while (start < len) {
        int end = start, last_space = -1;
        while (end < len && text_width(f, s + start, end - start + 1) <= maxw) {
            if (s[end] == ' ') last_space = end;
            end++;
        }
        if (end < len && last_space > start) end = last_space;
        draw_text(r, f, x, y + line * f->line_h, s + start, end - start, c);
        start = end;
        while (start < len && s[start] == ' ') start++;
        line++;
    }
}

/* ---------------- scene ---------------- */
static SDL_Texture *load_tex(SDL_Renderer *r, const char *dir, const char *name, double *ms) {
    char p[512];
    snprintf(p, sizeof p, "%s/%s", dir, name);
    Uint64 t0 = SDL_GetPerformanceCounter();
    SDL_Texture *t = tex_from_png(r, p);
    double dt = (SDL_GetPerformanceCounter() - t0) * 1000.0 / SDL_GetPerformanceFrequency();
    if (ms) *ms = dt;
    if (!t) logmsg("load %s failed: %s\n", p, stbi_failure_reason());
    else logmsg("loaded %-12s %6.1f ms\n", name, dt);
    return t;
}

static const char *LINES[][2] = {
    {"SPEAKER 1", "The first sample line is about this long, so the text box has to wrap it onto a second row at this size."},
    {"SPEAKER 2", "The second sample line is a little shorter, but it still needs to wrap at the end here."},
    {"SPEAKER 3", "A third line, short enough to end on the second row. It has two sentences."},
    {"SPEAKER 4", "The last one? It has a few marks! Is that enough? It should be, for a test of the font and wrapping."},
};

int main(int argc, char **argv) {
#ifdef __PSP__
    scePowerSetClockFrequency(333, 333, 166);
    const char *dir = "spike0a";
    logf_ = fopen("spike0a.log", "w");
#else
    const char *dir = argc > 1 ? argv[1] : "build/spike0a";
    logf_ = fopen("spike0a.log", "w");
#endif
    (void)argc; (void)argv;
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMECONTROLLER) < 0) { logmsg("SDL_Init: %s\n", SDL_GetError()); return 1; }
    mpg123_init();

    SDL_Window *win = SDL_CreateWindow("spike0a", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
#ifdef __PSP__
                                       SCREEN_W, SCREEN_H, 0);
#else
                                       SCREEN_W * 2, SCREEN_H * 2, 0);
#endif
    SDL_Renderer *ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    SDL_RenderSetLogicalSize(ren, SCREEN_W, SCREEN_H);
    SDL_RendererInfo info; SDL_GetRendererInfo(ren, &info);
    logmsg("renderer: %s\n", info.name);

    double ms, total_ms = 0;
    SDL_Texture *bg = load_tex(ren, dir, "bg.png", &ms); total_ms += ms;
    SDL_Texture *tb = load_tex(ren, dir, "textbox.png", &ms); total_ms += ms;
    SDL_Texture *spr[4];
    for (int i = 0; i < 4; i++) {
        char n[32]; snprintf(n, sizeof n, "spr%d.png", i);
        spr[i] = load_tex(ren, dir, n, &ms); total_ms += ms;
    }
    Font fdlg, fname;
    if (font_load(ren, &fdlg, dir, "dialogue") || font_load(ren, &fname, dir, "name")) return 1;
    logmsg("total image load: %.1f ms\n", total_ms);

    char p[512];
    snprintf(p, sizeof p, "%s/vo.mp3", dir);
    if (stream_open(&vo, p, 0, 1.0f)) return 1;
    snprintf(p, sizeof p, "%s/amb.mp3", dir);
    if (stream_open(&amb, p, 1, 0.6f)) return 1;

    SDL_AudioSpec want = {0}, have;
    want.freq = RATE; want.format = AUDIO_S16SYS; want.channels = 2; want.samples = 1024; want.callback = audio_cb;
    SDL_AudioDeviceID dev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
    if (!dev) { logmsg("audio: %s\n", SDL_GetError()); return 1; }
    logmsg("audio: %d Hz, %d ch, %d samples\n", have.freq, have.channels, have.samples);
    SDL_PauseAudioDevice(dev, 0);

    SDL_GameController *pad = SDL_NumJoysticks() > 0 ? SDL_GameControllerOpen(0) : NULL;
    (void)pad;

    Uint64 freq = SDL_GetPerformanceFrequency(), start = SDL_GetPerformanceCounter(), last = start;
    double worst = 0, sum = 0; long frames = 0; int line = 0, running = 1;
    const double BENCH_S = 60.0;
    while (running) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_QUIT) running = 0;
            if (e.type == SDL_KEYDOWN && e.key.keysym.sym == SDLK_ESCAPE) running = 0;
            if (e.type == SDL_KEYDOWN && e.key.keysym.sym == SDLK_SPACE) line = (line + 1) % 4;
            if (e.type == SDL_CONTROLLERBUTTONDOWN) {
                if (e.cbutton.button == SDL_CONTROLLER_BUTTON_START) running = 0;
                if (e.cbutton.button == SDL_CONTROLLER_BUTTON_A) line = (line + 1) % 4;
            }
        }
        /* Clock = audio playback position (what the real runtime will use). */
        double t = vo_samples / (double)RATE;
        if (vo.done) t = (SDL_GetPerformanceCounter() - start) / (double)freq;
        line = ((int)(t / 4.0)) % 4;

        SDL_SetRenderDrawColor(ren, 0, 0, 0, 255);
        SDL_RenderClear(ren);
        /* BG with slow zoom (like `linear 2.6 zoom 1.1 truecenter`) */
        double z = 1.0 + 0.1 * fmod(t, 6.0) / 6.0;
        SDL_Rect bgr = {(int)(SCREEN_W / 2 - 240 * z), (int)(Y_OFF + 135 - 135 * z), (int)(480 * z), (int)(270 * z)};
        SDL_RenderCopy(ren, bg, NULL, &bgr);
        /* 4 sprites: xalign tweens, fades, flips */
        for (int i = 0; i < 4; i++) {
            double ph = t * 0.25 + i * 0.25;
            double xa = 0.5 + 0.5 * sin(ph * 2 * M_PI); /* xalign 0..1 */
            int w = 150, h = 270;
            SDL_Rect d = {(int)(xa * (SCREEN_W - w)), Y_OFF + SCREEN_H - 2 - h, w, h};
            SDL_SetTextureAlphaMod(spr[i], (Uint8)(155 + 100 * fabs(cos(ph * M_PI))));
            SDL_RenderCopyEx(ren, spr[i], NULL, &d, 0, NULL, (i & 1) ? SDL_FLIP_HORIZONTAL : SDL_FLIP_NONE);
        }
        /* Text box (textbox.png is 480x57 at bottom) */
        SDL_Rect tbr = {0, Y_OFF + 270 - 57, 480, 57};
        SDL_RenderCopy(ren, tb, NULL, &tbr);
        SDL_Color blue = {0x27, 0x9b, 0xe8, 255}, black = {0, 0, 0, 255}, white = {255, 255, 255, 255};
        draw_text(ren, &fname, 90, Y_OFF + 270 - 57 + 2, LINES[line][0], (int)strlen(LINES[line][0]), blue);
        draw_wrapped(ren, &fdlg, 80, Y_OFF + 270 - 57 + 16, 330, LINES[line][1], black);

        Uint64 now = SDL_GetPerformanceCounter();
        double dt = (now - last) * 1000.0 / freq;
        last = now;
        if (frames > 10) { sum += dt; if (dt > worst) worst = dt; }
        frames++;
        char hud[96];
        double audio_ms = audio_calls ? audio_cycles * 1000.0 / freq / audio_calls : 0;
        snprintf(hud, sizeof hud, "%.1f fps  frame %.1fms  audio cb %.2fms  t=%.1f", frames > 11 ? 1000.0 / (sum / (frames - 11)) : 0, dt, audio_ms, t);
        draw_text(ren, &fdlg, 2, 2, hud, (int)strlen(hud), white);
#ifndef __PSP__
        static int shot = 0;
        if (!shot && t > 5.0) {
            shot = 1;
            int ow, oh; SDL_GetRendererOutputSize(ren, &ow, &oh);
            unsigned char *buf = malloc((size_t)ow * oh * 4);
            SDL_RenderReadPixels(ren, NULL, SDL_PIXELFORMAT_ABGR8888, buf, ow * 4);
            stbi_write_png("spike0a_shot.png", ow, oh, 4, buf, ow * 4);
            free(buf);
        }
        if (getenv("SPIKE_SECONDS") && (now - start) / (double)freq > atof(getenv("SPIKE_SECONDS"))) running = 0;
#endif
        SDL_RenderPresent(ren);

        if ((now - start) / (double)freq > BENCH_S) running = 0;
    }
    double avg = frames > 11 ? sum / (frames - 11) : 0;
    double audio_ms = audio_calls ? audio_cycles * 1000.0 / freq / audio_calls : 0;
    /* audio cb handles have.samples frames = have.samples/RATE s of audio; CPU share = cb time / that */
    logmsg("RESULT frames=%ld avg_frame=%.2fms (%.1f fps) worst=%.2fms audio_cb=%.2fms per %d frames (~%.0f%% CPU) vo_clock=%.2fs\n",
           frames, avg, avg > 0 ? 1000.0 / avg : 0, worst, audio_ms, have.samples,
           100.0 * audio_ms / (have.samples * 1000.0 / RATE), vo_samples / (double)RATE);
    SDL_CloseAudioDevice(dev);
    if (logf_) fclose(logf_);
    SDL_Quit();
#ifdef __PSP__
    sceKernelExitGame();
#endif
    return 0;
}
