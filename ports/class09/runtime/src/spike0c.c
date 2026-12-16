/* Phase 0c cutscene spike: MPEG-1 video (pl_mpeg, software) + MP3 audio (mpg123) synced to the audio clock.
 * Logs per-stage cost (decode / YCbCr->RGB / upload+draw) and dropped frames to spike0c.log.
 *
 * Desktop: spike0c <dir with NAME.m1v + NAME.mp3> [NAME] [seconds]
 * PSP:     ./video/opening.m1v + .mp3 next to EBOOT; plays 40 s then exits.
 * Env/arg CONVERT: 0 = pl_mpeg rgba convert (default), 1 = custom RGB565 convert.
 */
#include <SDL.h>
#include <mpg123.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

#define PL_MPEG_IMPLEMENTATION
#include "pl_mpeg.h"
#ifdef __PSP__
#include <pspkernel.h>
#include <psppower.h>
#include <pspdmac.h>
#include <pspge.h>
#include <malloc.h>
#endif

#define RATE 44100
static FILE *logf_;
static void logmsg(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt); vfprintf(stderr, fmt, ap); va_end(ap);
    if (logf_) { va_start(ap, fmt); vfprintf(logf_, fmt, ap); va_end(ap); fflush(logf_); }
}

static mpg123_handle *mh;
static int channels;
static volatile Sint64 clock_frames;
static volatile int audio_done;

static void audio_cb(void *ud, Uint8 *stream, int len) {
    (void)ud;
    static Sint16 tmp[8192 * 2];
    Sint16 *o = (Sint16 *)stream;
    int frames = len / 4, got_total = 0;
    while (got_total < frames && !audio_done) {
        size_t bytes = 0;
        int want = frames - got_total; if (want > 4096) want = 4096;
        int r = mpg123_read(mh, (unsigned char *)tmp, (size_t)want * channels * 2, &bytes);
        int got = (int)(bytes / (2 * channels));
        for (int i = 0; i < got; i++) {
            o[(got_total + i) * 2] = tmp[i * channels];
            o[(got_total + i) * 2 + 1] = channels == 2 ? tmp[i * 2 + 1] : tmp[i];
        }
        got_total += got;
        if (r == MPG123_DONE || (r != MPG123_OK && r != MPG123_NEW_FORMAT && got == 0)) audio_done = 1;
    }
    for (int i = got_total * 2; i < frames * 2; i++) o[i] = 0;
    clock_frames += frames;
}

/* YCbCr 4:2:0 -> RGB565 with lookup tables (BT.601 studio range, as pl_mpeg). 2x2 pixels share one chroma pair. */
static int16_t t_rv[256], t_gu[256], t_gv[256], t_bu[256], t_y[256];
static uint16_t t_r[1024], t_g[1024], t_b[1024]; /* clamp+pack, index = value + 384 */
static void lut_init(int bgr) {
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

/* Stress mode (file "video/list.txt" present): decode+convert every listed video as fast as possible.
 * Reports per video the worst 1-second window (ms of work per frame) and the worst single frame. */
static void stress_all(Uint16 *buf) {
    FILE *lf = fopen("video/list.txt", "r");
    char name[128];
    Uint64 hz = SDL_GetPerformanceFrequency();
    double worst_all = 0;
    while (lf && fscanf(lf, "%127s", name) == 1) {
        char p[256]; snprintf(p, sizeof p, "video/%s.m1v", name);
        plm_buffer_t *b = plm_buffer_create_with_filename(p);
        if (!b) { logmsg("STRESS %s: open failed\n", name); continue; }
        plm_video_t *v = plm_video_create_with_buffer(b, 1);
        int fps = (int)(plm_video_get_framerate(v) + 0.5), n = 0;
        double win = 0, worst_win = 0, worst_frame = 0, total = 0;
        for (;;) {
            Uint64 a = SDL_GetPerformanceCounter();
            if (n >= 1500) break; /* first 50 s: covers the opening's heaviest stretch, keeps the hardware run short */
            plm_frame_t *f = plm_video_decode(v);
            if (!f) break;
            frame_to_565(f, buf, f->width);
            if (n == 1500 && strcmp(name, "opening") == 0) {
                FILE *o = fopen("frame1500.raw", "wb"); fwrite(buf, 2, (size_t)f->width * f->height, o); fclose(o);
            }
            double ms = (SDL_GetPerformanceCounter() - a) * 1000.0 / hz;
            total += ms; win += ms; n++;
            if (ms > worst_frame) worst_frame = ms;
            if (n % fps == 0) { if (win / fps > worst_win) worst_win = win / fps; win = 0; }
        }
        logmsg("STRESS %-12s %5d frames  avg %5.2f ms  worst 1s window %5.2f ms/frame  worst frame %5.2f ms\n",
               name, n, n ? total / n : 0, worst_win, worst_frame);
        if (worst_win > worst_all) worst_all = worst_win;
        plm_video_destroy(v);
    }
    logmsg("STRESS DONE worst 1s window over all videos: %.2f ms/frame (budget 33.4 ms incl. upload ~1 ms)\n", worst_all);
    if (lf) fclose(lf);
}

int main(int argc, char **argv) {
    const char *dir = "video", *name = "opening";
    double run_s = 30;
    int conv = 0, use_lock = 0;
#ifdef __PSP__
    scePowerSetClockFrequency(333, 333, 166);
    logf_ = fopen("spike0c.log", "w");
    conv = 1;
    (void)argc; (void)argv;
#else
    logf_ = fopen("spike0c.log", "w");
    if (argc > 1) dir = argv[1];
    if (argc > 2) name = argv[2];
    if (argc > 3) run_s = atof(argv[3]);
    if (getenv("CONVERT")) conv = atoi(getenv("CONVERT"));
    use_lock = getenv("LOCK") != NULL;
#endif
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO) < 0) return 1;
    SDL_Window *win = SDL_CreateWindow("spike0c", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, 480, 272, 0);
    SDL_Renderer *ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    SDL_RendererInfo ri; SDL_GetRendererInfo(ren, &ri);
    logmsg("renderer %s, texture formats:", ri.name);
    for (Uint32 i = 0; i < ri.num_texture_formats; i++) logmsg(" %s", SDL_GetPixelFormatName(ri.texture_formats[i]));
    /* pack 565 in whichever channel order the renderer takes natively, so SDL never converts behind our back */
    Uint32 fmt565 = SDL_PIXELFORMAT_RGB565;
    for (Uint32 i = 0; i < ri.num_texture_formats; i++)
        if (ri.texture_formats[i] == SDL_PIXELFORMAT_BGR565) fmt565 = SDL_PIXELFORMAT_BGR565;
    for (Uint32 i = 0; i < ri.num_texture_formats; i++)
        if (ri.texture_formats[i] == SDL_PIXELFORMAT_RGB565) fmt565 = SDL_PIXELFORMAT_RGB565;
    lut_init(fmt565 == SDL_PIXELFORMAT_BGR565);
    logmsg("\n565 texture format: %s", SDL_GetPixelFormatName(fmt565));
    logmsg("\nconvert mode: %s, %s\n", conv ? "LUT RGB565" : "pl_mpeg RGBA", use_lock ? "lock/unlock" : "SDL_UpdateTexture");

#ifdef __PSP__
    {   /* microbenchmark: what does a 480x272x2 frame copy cost by each route? */
        const int N = 480 * 272 * 2, R = 10;
        unsigned char *a = memalign(64, N), *b = memalign(64, N);
        memset(a, 1, N);
        Uint64 hz0 = SDL_GetPerformanceFrequency(), t0 = SDL_GetPerformanceCounter();
        for (int i = 0; i < R; i++) memcpy(b, a, N);
        Uint64 t1 = SDL_GetPerformanceCounter();
        for (int i = 0; i < R; i++) sceKernelDcacheWritebackAll();
        Uint64 t2 = SDL_GetPerformanceCounter();
        sceKernelDcacheWritebackRange(a, N);
        for (int i = 0; i < R; i++) sceDmacMemcpy(b, a, N);
        Uint64 t3 = SDL_GetPerformanceCounter();
        unsigned char *vram = (unsigned char *)sceGeEdramGetAddr() + 0x180000; /* scratch area, before textures exist */
        for (int i = 0; i < R; i++) sceDmacMemcpy(vram, a, N);
        Uint64 t4 = SDL_GetPerformanceCounter();
        logmsg("bench per op: memcpy RAM %.2f ms, DcacheWritebackAll %.3f ms, DMA RAM->RAM %.2f ms, DMA RAM->VRAM %.2f ms\n",
               (t1 - t0) * 1000.0 / hz0 / R, (t2 - t1) * 1000.0 / hz0 / R, (t3 - t2) * 1000.0 / hz0 / R, (t4 - t3) * 1000.0 / hz0 / R);
        free(a); free(b);
    }
#endif
    char p[512];
    snprintf(p, sizeof p, "%s/%s.m1v", dir, name);
    plm_buffer_t *buf = plm_buffer_create_with_filename(p);
    if (!buf) { logmsg("open %s failed\n", p); return 1; }
    plm_video_t *vid = plm_video_create_with_buffer(buf, 1);
    double fps = plm_video_get_framerate(vid);
    int w = plm_video_get_width(vid), h = plm_video_get_height(vid);
    logmsg("video %dx%d @ %.3f fps\n", w, h, fps);

    int err;
    mpg123_init();
    mh = mpg123_new(NULL, &err);
    mpg123_format_none(mh);
    mpg123_format(mh, RATE, MPG123_MONO | MPG123_STEREO, MPG123_ENC_SIGNED_16);
    snprintf(p, sizeof p, "%s/%s.mp3", dir, name);
    if (mpg123_open(mh, p) != MPG123_OK) { logmsg("open %s failed\n", p); return 1; }
    long rate; int enc; mpg123_getformat(mh, &rate, &channels, &enc);

    /* two textures, alternated: updating the one the queued frame is not drawing avoids SDL flushing and waiting on the GE */
    SDL_Texture *texs[2], *tex;
    for (int i = 0; i < 2; i++) texs[i] = SDL_CreateTexture(ren, conv ? fmt565 : SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STREAMING, w, h);
    int cur = 0;
    tex = texs[0];
    void *pixels = malloc((size_t)w * h * 4);

    SDL_AudioSpec want = {0}, have;
    want.freq = RATE; want.format = AUDIO_S16SYS; want.channels = 2; want.samples = 1024; want.callback = audio_cb;
    SDL_AudioDeviceID dev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
    SDL_PauseAudioDevice(dev, 0);

    Uint64 hz = SDL_GetPerformanceFrequency();
    double t_dec = 0, t_conv = 0, t_draw = 0, t_upd = 0, win_t_upd = 0;
    long decoded = 0, shown = 0, dropped = 0, win_dec = 0, win_shown = 0;
    double win_t_dec = 0, win_t_conv = 0, win_t_draw = 0, next_report = 5;
    int running = 1, have_frame = 0;
    while (running) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) if (e.type == SDL_QUIT || e.type == SDL_KEYDOWN) running = 0;
        double t = clock_frames / (double)RATE;
        long target = (long)(t * fps);
        plm_frame_t *frame = NULL;
        /* decode until we reach the frame for the current audio time; frames we pass over are dropped */
        while (decoded <= target) {
            Uint64 a = SDL_GetPerformanceCounter();
            plm_frame_t *f = plm_video_decode(vid);
            double d = (SDL_GetPerformanceCounter() - a) * 1000.0 / hz;
            t_dec += d; win_t_dec += d; win_dec++;
            if (!f) { running = 0; break; }
            if (frame) dropped++;
            frame = f; decoded++;
        }
        if (frame) {
            cur ^= 1; tex = texs[cur];
            Uint64 a = SDL_GetPerformanceCounter();
            void *dst; int pitch;
            int locked = use_lock && SDL_LockTexture(tex, NULL, &dst, &pitch) == 0;
            if (!locked) { dst = pixels; pitch = conv ? w * 2 : w * 4; }
            if (conv) frame_to_565(frame, dst, pitch / 2);
            else plm_frame_to_rgba(frame, dst, pitch);
            Uint64 b = SDL_GetPerformanceCounter();
            if (locked) SDL_UnlockTexture(tex); else SDL_UpdateTexture(tex, NULL, pixels, pitch);
            Uint64 c2 = SDL_GetPerformanceCounter();
            have_frame = 1;
            double c = (b - a) * 1000.0 / hz, u = (c2 - b) * 1000.0 / hz;
            t_conv += c; win_t_conv += c; win_t_upd += u; t_upd += u;
            shown++; win_shown++;
        }
        Uint64 a = SDL_GetPerformanceCounter();
        SDL_RenderClear(ren);
        if (have_frame) SDL_RenderCopy(ren, tex, NULL, NULL);
        SDL_RenderPresent(ren);
        double d = (SDL_GetPerformanceCounter() - a) * 1000.0 / hz;
        t_draw += d; win_t_draw += d;
        if (t >= next_report) {
            logmsg("t=%5.1f  decode %.2f ms/frame  convert %.2f ms  upload %.2f ms  draw+present %.2f ms  shown %ld  dropped %ld (window: %ld decoded, %ld shown)\n",
                   t, win_dec ? win_t_dec / win_dec : 0, win_shown ? win_t_conv / win_shown : 0, win_shown ? win_t_upd / win_shown : 0, win_t_draw / (win_shown ? win_shown : 1),
                   shown, dropped, win_dec, win_shown);
            win_t_dec = win_t_conv = win_t_draw = win_t_upd = 0; win_dec = win_shown = 0; next_report += 5;
        }
        if (t > run_s || audio_done) running = 0;
    }
    double t = clock_frames / (double)RATE;
    logmsg("RESULT %s: %.1f s played, %ld decoded, %ld shown, %ld dropped (%.1f%%), avg decode %.2f ms, convert %.2f ms, upload %.2f ms; budget per frame %.1f ms\n",
           name, t, decoded, shown, dropped, decoded ? 100.0 * dropped / decoded : 0, decoded ? t_dec / decoded : 0,
           shown ? t_conv / shown : 0, shown ? t_upd / shown : 0, 1000.0 / fps);
    SDL_CloseAudioDevice(dev);
    {   /* then, if video/list.txt exists, the flat-out stress pass over every listed cutscene */
        FILE *lt = fopen("video/list.txt", "r");
        if (lt) { fclose(lt); stress_all(pixels); }
    }
    if (logf_) fclose(logf_);
    SDL_Quit();
#ifdef __PSP__
    sceKernelExitGame();
#endif
    return 0;
}
