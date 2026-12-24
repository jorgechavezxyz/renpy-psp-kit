/* See psp_avc.h. Only built for PSP. Call order and arguments follow PPSSPP's pspautotests (tests/video/mpeg),
 * which document real-firmware behaviour: modules, sceMpegInit, ringbuffer, create, regist, ES buffer + AU,
 * PSMF header through sceMpegQueryStreamOffset, then Put / GetAvcAu / AvcDecode. */
#ifdef __PSP__
#include "psp_avc.h"
#include <pspkernel.h>
#include <psputility.h>
#include <pspmpeg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <malloc.h>

static void nolog(const char *fmt, ...) { (void)fmt; }
void (*avc_log)(const char *fmt, ...) = nolog;

#define PACK 2048
#define RB_PACKETS 512
#define ERR_NO_DATA 0x80618001u
#define GOP_FRAMES 59   /* pmfmux / encoder: fixed GOPs */
#define MAX_GOPS 1024

struct AvcStream {
    SceMpeg mpeg;
    SceMpegRingbuffer rb;
    uint32_t rb_pad[16]; /* firmware's ringbuffer struct is larger than pspsdk's declaration (it writes a gp field) */
    SceMpegStream *vs;
    SceMpegAu au;
    void *rb_mem, *mpeg_mem, *es;
    SceUID fd;
    SceInt32 offset;
    char path[256];
    int pack_no;              /* packs read since the stream start */
    int ngop; int gop_pack[MAX_GOPS]; /* pack number of each GOP start seen so far (system header at byte 14) */
    int eof, drained, flushed, frames;
};

/* step-by-step trace of the first stream's setup and first frames (real-hardware debugging) */
static int g_trace = 0; /* set to 1 to trace setup and the first frames (real-hardware debugging) */
#define TR(...) do { if (g_trace) avc_log(__VA_ARGS__); } while (0)

static int g_ready = -1;

static int load_ok(int r) { return r >= 0 || (unsigned)r == 0x80020139u; /* already loaded */ }

int avc_global_init(void) {
    if (g_ready >= 0) return g_ready ? 0 : -1;
    int r1 = sceUtilityLoadModule(PSP_MODULE_AV_AVCODEC);
    avc_log("avc: avcodec %08x\n", r1);
    int r2 = sceUtilityLoadModule(PSP_MODULE_AV_MPEGBASE);
    avc_log("avc: mpegbase %08x\n", r2);
    int r3 = load_ok(r1) && load_ok(r2) ? sceMpegInit() : -1;
    avc_log("avc: mpeginit %08x\n", r3);
    g_ready = load_ok(r1) && load_ok(r2) && r3 >= 0;
    return g_ready ? 0 : -1;
}

static SceInt32 rb_fill(ScePVoid data, SceInt32 packets, ScePVoid param) {
    AvcStream *s = param;
    if (packets <= 0) return 0;
    TR("  cb fill %d\n", (int)packets);
    int n = sceIoRead(s->fd, data, PACK * packets);
    if (n < PACK * packets) s->eof = 1;
    for (int i = 0; n > 0 && i < n / PACK; i++, s->pack_no++) {
        const unsigned char *pk = (const unsigned char *)data + i * PACK + 14;
        if (pk[0] == 0 && pk[1] == 0 && pk[2] == 1 && pk[3] == 0xBB) {
            int g = s->ngop;
            if (g < MAX_GOPS && (g == 0 || s->gop_pack[g - 1] < s->pack_no)) { s->gop_pack[g] = s->pack_no; s->ngop++; }
        }
    }
    TR("  cb read %d bytes\n", n);
    return n > 0 ? n / PACK : 0;
}

/* read up to `most` packs (2 KB each). Filling the whole ring buffer (1 MB) in one go cost a dropped frame at every loop
 * of the title video; a few packs more than a frame uses fill it within a second or so */
#define FEED_FRAME 16
#define FEED_START 64
static void feed(AvcStream *s, int most) {
    if (s->eof) return;
    int avail = sceMpegRingbufferAvailableSize(&s->rb);
    if (avail > most) avail = most;
    if (avail > 0) {
        TR("  put %d\n", avail);
        int r = sceMpegRingbufferPut(&s->rb, avail, avail);
        TR("  put -> %08x  (rb read %u written %u avail %u, free now %d)\n", r, (unsigned)s->rb.iUnk0,
           (unsigned)s->rb.iUnk1, (unsigned)s->rb.iUnk2, sceMpegRingbufferAvailableSize(&s->rb));
        if (r < 0) { avc_log("avc put %08x\n", r); s->eof = 1; }
    }
}

static int setup(AvcStream *s) {
    int r;
    int rbsize = sceMpegRingbufferQueryMemSize(RB_PACKETS);
    s->rb_mem = memalign(64, rbsize);
    TR("  rb %d bytes at %p\n", rbsize, s->rb_mem);
    if (!s->rb_mem) return -1;
    r = sceMpegRingbufferConstruct(&s->rb, RB_PACKETS, s->rb_mem, rbsize, rb_fill, s);
    TR("  rb construct %08x\n", r);
    if (r < 0) return -1;
    int msize = sceMpegQueryMemSize(0);
    s->mpeg_mem = memalign(64, msize);
    TR("  mpeg %d bytes at %p\n", msize, s->mpeg_mem);
    if (!s->mpeg_mem) return -1;
    r = sceMpegCreate(&s->mpeg, s->mpeg_mem, msize, &s->rb, AVC_STRIDE, 0, 0);
    TR("  create %08x\n", r);
    if (r < 0) return -1;
    s->vs = sceMpegRegistStream(&s->mpeg, 0, 0);
    TR("  regist %p\n", s->vs);
    if (!s->vs) return -1;
    s->es = sceMpegMallocAvcEsBuf(&s->mpeg);
    TR("  esbuf %p\n", s->es);
    if (!s->es) return -1;
    r = sceMpegInitAu(&s->mpeg, s->es, &s->au);
    TR("  initau %08x\n", r);
    if (r < 0) return -1;
    /* the PSMF header: firmware learns the stream layout here; the program stream starts at the returned offset */
    void *hdr = memalign(64, PACK);
    if (!hdr) return -1;
    sceIoLseek32(s->fd, 0, PSP_SEEK_SET);
    int n = sceIoRead(s->fd, hdr, PACK);
    s->offset = 0;
    r = n == PACK ? sceMpegQueryStreamOffset(&s->mpeg, hdr, &s->offset) : -1;
    TR("  stream offset %08x -> %d\n", r, (int)s->offset);
    free(hdr);
    if (r < 0) return -1;
    sceIoLseek32(s->fd, s->offset, PSP_SEEK_SET);
    return 0;
}

static void teardown(AvcStream *s) {
    if (s->es) sceMpegFreeAvcEsBuf(&s->mpeg, s->es);
    /* pspsdk declares the handle by value, but firmware takes a pointer like every other sceMpeg call
     * (passing the value crashed the console at cleanup) */
    if (s->vs) ((void (*)(SceMpeg *, SceMpegStream *))sceMpegUnRegistStream)(&s->mpeg, s->vs);
    if (s->mpeg_mem) { sceMpegDelete(&s->mpeg); free(s->mpeg_mem); }
    if (s->rb_mem) { sceMpegRingbufferDestruct(&s->rb); free(s->rb_mem); }
    s->es = s->mpeg_mem = s->rb_mem = NULL; s->vs = NULL;
}

AvcStream *avc_open(const char *path) {
    if (avc_global_init() != 0) return NULL;
    AvcStream *s = memalign(64, sizeof *s);
    if (!s) return NULL;
    memset(s, 0, sizeof *s);
    TR("avc open %s\n", path);
    snprintf(s->path, sizeof s->path, "%s", path);
    s->fd = sceIoOpen(path, PSP_O_RDONLY, 0);
    if (s->fd < 0 || setup(s) != 0) { avc_log("avc open %s failed\n", path); avc_close(s); return NULL; }
    feed(s, FEED_START);
    return s;
}

/* The output argument of sceMpegAvcDecode is ambiguous (the reverse-engineered tests are unsure whether firmware
 * takes the buffer or a pointer to it). buf's first word points 64 bytes in: if firmware dereferences it, the
 * frame lands at buf+64 and the first word is untouched; if it takes buf itself, the frame overwrites that word.
 * Either way nothing outside buf is written. */
int avc_next(AvcStream *s, void *buf, const uint32_t **frame) {
    uint32_t *b = buf;
    uint32_t inner = (uint32_t)(uintptr_t)(b + 16);
    for (int guard = 0; guard < 64; guard++) {
        if (s->drained) {
            if (s->flushed) return 0;
            s->flushed = 1;
            SceInt32 status = 0;
            b[0] = inner;
            sceKernelDcacheWritebackInvalidateRange(b, AVC_BUF_BYTES);
            sceMpegAvcDecodeStop(&s->mpeg, AVC_STRIDE, (ScePVoid)b, &status);
            if (status > 0) {
                sceKernelDcacheInvalidateRange(b, AVC_BUF_BYTES);
                *frame = b[0] == inner ? b + 16 : b;
                return 1;
            }
            return 0;
        }
        if (sceMpegRingbufferAvailableSize(&s->rb) > RB_PACKETS - 64) feed(s, FEED_FRAME); /* running low: avc_idle had no turn */
        SceInt32 attr = 0;
        TR("  getau %d\n", s->frames);
        int r = sceMpegGetAvcAu(&s->mpeg, s->vs, &s->au, &attr);
        TR("  getau -> %08x size %u\n", r, (unsigned)s->au.iAuSize);
        if (r < 0) {
            if ((unsigned)r == ERR_NO_DATA && s->eof) { s->drained = 1; continue; }
            if ((unsigned)r == ERR_NO_DATA) { feed(s, FEED_START); continue; }
            avc_log("avc getau %08x\n", r); return -1;
        }
        SceInt32 done = 0;
        b[0] = inner;
        sceKernelDcacheWritebackInvalidateRange(b, AVC_BUF_BYTES);
        TR("  decode\n");
        r = sceMpegAvcDecode(&s->mpeg, &s->au, AVC_STRIDE, (ScePVoid)b, &done);
        TR("  decode -> %08x done %d\n", r, (int)done);
        if (r < 0) { avc_log("avc decode %08x\n", r); return -1; }
        if (done) {
            sceKernelDcacheInvalidateRange(b, AVC_BUF_BYTES);
            *frame = b[0] == inner ? b + 16 : b;
            if (g_trace) avc_log("  frame %d at %s\n", s->frames, *frame == b ? "buf" : "buf+64");
            if (++s->frames >= 5 && g_trace) { g_trace = 0; avc_log("avc: trace off after 5 frames\n"); }
            return 1;
        }
    }
    return -1;
}

/* between two pictures: read ahead, so that the frame that decodes does not have to */
void avc_idle(AvcStream *s) { if (s && s->rb_mem && !s->drained && sceMpegRingbufferAvailableSize(&s->rb) >= FEED_FRAME) feed(s, FEED_FRAME); }

void avc_suspend(AvcStream *s) {
    if (!s) return;
    teardown(s);
    if (s->fd >= 0) sceIoClose(s->fd);
    s->fd = -1;
}

int avc_resume(AvcStream *s, int frame) {
    if (!s || avc_global_init() != 0) return -1;
    s->fd = sceIoOpen(s->path, PSP_O_RDONLY, 0);
    if (s->fd < 0 || setup(s) != 0) {
        avc_log("avc resume %s failed\n", s->path);
        teardown(s);
        if (s->fd >= 0) sceIoClose(s->fd);
        s->fd = -1;
        return -1;
    }
    int g = frame / GOP_FRAMES;
    if (g >= s->ngop) g = s->ngop - 1;  /* index only covers what was read; read-ahead keeps it ahead of playback */
    if (g < 0) g = 0;
    int pack = s->ngop ? s->gop_pack[g] : 0;
    sceIoLseek32(s->fd, s->offset + pack * PACK, PSP_SEEK_SET);
    s->pack_no = pack;
    s->ngop = g; /* later GOP starts are re-recorded as they are read again */
    s->eof = s->drained = s->flushed = 0;
    feed(s, FEED_START);
    avc_log("avc resume %s at frame %d (gop %d, pack %d)\n", s->path, g * GOP_FRAMES, g, pack);
    return g * GOP_FRAMES;
}

int avc_rewind(AvcStream *s) {
    /* flush the demuxer and decoder and refill from the start of the stream (every pass starts with an IDR frame);
     * full rebuild only if that fails */
    sceIoLseek32(s->fd, s->offset, PSP_SEEK_SET);
    s->eof = s->drained = s->flushed = 0;
    s->pack_no = 0;
    if (sceMpegFlushAllStream(&s->mpeg) >= 0 && sceMpegInitAu(&s->mpeg, s->es, &s->au) >= 0) { feed(s, FEED_START); return 0; }
    avc_log("avc flush rewind failed, rebuilding\n");
    teardown(s);
    if (setup(s) != 0) return -1;
    feed(s, FEED_START);
    return 0;
}

void avc_global_finish(void) {
    if (g_ready != 1) return;
    sceMpegFinish();
    int r1 = sceUtilityUnloadModule(PSP_MODULE_AV_MPEGBASE);
    int r2 = sceUtilityUnloadModule(PSP_MODULE_AV_AVCODEC);
    avc_log("avc: finish, unload %08x %08x\n", r1, r2);
    g_ready = -1;
}

void avc_close(AvcStream *s) {
    if (!s) return;
    teardown(s);
    if (s->fd >= 0) sceIoClose(s->fd);
    free(s);
}
#endif
