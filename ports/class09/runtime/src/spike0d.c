/* Spike 0d: hardware H.264 decode (sceMpeg) benchmark. PSP only.
 * For every name in video/listavc.txt: decodes video/NAME.pmf as fast as possible while showing each frame,
 * logs per-frame cost (decode, upload+draw) and dumps frame 900 of the first video to avcframe.raw (512x272 ABGR8888).
 * Log: spike0d.log */
#include <SDL.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <malloc.h>
#include "psp_avc.h"
#include <pspiofilemgr.h>

static FILE *lf;
static void logmsg(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt); vfprintf(stderr, fmt, ap); va_end(ap);
    if (lf) { va_start(ap, fmt); vfprintf(lf, fmt, ap); va_end(ap); fclose(lf); sceIoSync("ms0:", 0); lf = fopen("spike0d.log", "a"); }
}

int main(int argc, char **argv) {
    (void)argc; (void)argv;
    lf = fopen("spike0d.log", "w");
    logmsg("spike0d start\n");
    avc_log = logmsg;
    if (SDL_Init(SDL_INIT_VIDEO) != 0) { logmsg("SDL_Init: %s\n", SDL_GetError()); return 1; }
    SDL_Window *w = SDL_CreateWindow("spike0d", 0, 0, 480, 272, 0);
    SDL_Renderer *r = SDL_CreateRenderer(w, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    SDL_Texture *tex = SDL_CreateTexture(r, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STREAMING, 512, 272);
    void *buf = memalign(64, AVC_BUF_BYTES); const uint32_t *fr = NULL;
    if (avc_global_init() != 0) { logmsg("RESULT hardware decode unavailable\n"); SDL_Quit(); return 0; }
    Uint64 hz = SDL_GetPerformanceFrequency();
    FILE *list = fopen("video/listavc.txt", "r");
    char name[128]; int first = 1; double worst_all = 0;
    while (list && fscanf(list, "%127s", name) == 1) {
        char p[256]; snprintf(p, sizeof p, "video/%s.pmf", name);
        AvcStream *s = avc_open(p);
        if (!s) { logmsg("AVC %s: open failed\n", name); continue; }
        int n = 0, fps = 30; double total = 0, up = 0, win = 0, worst_win = 0, worst = 0;
        for (;;) {
            Uint64 a = SDL_GetPerformanceCounter();
            int got = avc_next(s, buf, &fr);
            if (got <= 0) { if (got < 0) logmsg("AVC %s: error at frame %d\n", name, n); break; }
            Uint64 b = SDL_GetPerformanceCounter();
            SDL_UpdateTexture(tex, NULL, fr, AVC_STRIDE * 4);
            SDL_Rect src = { 0, 0, 480, 272 };
            SDL_RenderCopy(r, tex, &src, NULL);
            SDL_RenderPresent(r); /* vsync: caps the loop at 60 fps, so decode time is what we measure */
            double ms = (b - a) * 1000.0 / hz;
            up += (SDL_GetPerformanceCounter() - b) * 1000.0 / hz;
            total += ms; win += ms; n++;
            if (ms > worst) worst = ms;
            if (n % fps == 0) { if (win / fps > worst_win) worst_win = win / fps; win = 0; }
            if (first && n == 900) { FILE *o = fopen("avcframe.raw", "wb"); fwrite(fr, 4, AVC_STRIDE * 272, o); fclose(o); }
            SDL_Event e; while (SDL_PollEvent(&e)) {}
            if (n >= 1500) break;
        }
        /* rewind check: the game loops some videos */
        int rw = n > 0 ? avc_rewind(s) : -8, again = rw == 0 ? avc_next(s, buf, &fr) : -9;
        logmsg("AVC %-12s %5d frames  decode avg %5.2f ms  worst 1s window %5.2f  worst frame %5.2f  (upload+draw+vsync avg %5.2f)  rewind %d/%d\n",
               name, n, n ? total / n : 0, worst_win, worst, n ? up / n : 0, rw, again);
        if (worst_win > worst_all) worst_all = worst_win;
        avc_close(s); first = 0;
    }
    logmsg("AVC DONE worst 1s window %.2f ms/frame (budget 33.4)\n", worst_all);
    if (list) fclose(list);
    avc_global_finish();
    if (lf) fclose(lf);
    SDL_Quit();
    return 0;
}
