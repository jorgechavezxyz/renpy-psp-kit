/* Hardware H.264 cutscene decoding on PSP (sceMpeg / Media Engine).
 * Input: video/NAME.pmf = 2048-byte PSMF header + MPEG-2 program stream (2048-byte packs, H.264 on stream 0xE0),
 * written by tools/assets.py. Output: ABGR8888 frames (the decoder's default format), AVC_STRIDE px per row. */
#ifndef PSP_AVC_H
#define PSP_AVC_H
#include <stdint.h>

#define AVC_STRIDE 512
#define AVC_H 272
/* frame buffers handed to avc_next must be this big and 64-byte aligned (see the decode note in psp_avc.c) */
#define AVC_BUF_BYTES (AVC_STRIDE * AVC_H * 4 + 64)

int  avc_global_init(void);           /* load modules + sceMpegInit; returns 0 if hardware decode is usable */
typedef struct AvcStream AvcStream;
AvcStream *avc_open(const char *path); /* NULL on failure (logged via avc_log) */
/* decode the next frame into buf. returns 1 and sets *frame to the pixels (inside buf), 0 at end, <0 on error */
int  avc_next(AvcStream *s, void *buf, const uint32_t **frame);
int  avc_rewind(AvcStream *s);
void avc_close(AvcStream *s);
/* PSP sleep: avc_suspend frees the decoder and file (keeps the stream's GOP index); after wake, avc_resume rebuilds
 * it at the GOP holding `frame` and returns that GOP's first frame number (or <0). Files use fixed 59-frame GOPs. */
void avc_idle(AvcStream *s); /* call on frames without a new picture */
void avc_suspend(AvcStream *s);
int  avc_resume(AvcStream *s, int frame);
void avc_global_finish(void);         /* before exiting: sceMpegFinish + unload modules (exiting with them live crashed) */
extern void (*avc_log)(const char *fmt, ...);

#endif
