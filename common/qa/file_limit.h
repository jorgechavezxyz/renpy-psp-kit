/* Test only: allow no more than FDMAX open files, as a real PSP does (about 8; PPSSPP and the desktop do not mind).
 * Build the desktop player with `-DFDMAX=8 -include common/qa/file_limit.h`. Prints every new peak with the names of the
 * open files, and each refusal; with FDABORT=1 in the environment a refusal ends the program, so a test run fails.
 * Counts fopen/fclose and two-argument open/close in the file that includes it. */
#ifndef FDCOUNT_H
#define FDCOUNT_H
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#ifndef FDMAX
#define FDMAX 10
#endif
static int fdc_n, fdc_peak, fdc_refused; static char fdc_name[4096][96];
static void fdc_list(const char *why, const char *p) {
    fprintf(stderr, "FD %s %s (open %d):", why, p, fdc_n);
    for (int i = 0; i < 4096; i++) if (fdc_name[i][0]) fprintf(stderr, " %s", fdc_name[i]);
    fprintf(stderr, "\n");
}
static int fdc_room(const char *p) { if (__sync_fetch_and_add(&fdc_n, 0) >= FDMAX) { __sync_fetch_and_add(&fdc_refused, 1); fdc_list("REFUSED", p); if (getenv("FDABORT")) abort(); return 0; } return 1; }
static void fdc_add(int fd, const char *p) { int n = __sync_add_and_fetch(&fdc_n, 1); const char *b = strrchr(p, '/'); snprintf(fdc_name[fd & 4095], 96, "%s", b ? b + 1 : p); if (n > fdc_peak) { fdc_peak = n; fdc_list("PEAK", p); } }
static void fdc_del(int fd) { if (fdc_name[fd & 4095][0]) { fdc_name[fd & 4095][0] = 0; __sync_sub_and_fetch(&fdc_n, 1); } }
static FILE *fdc_fopen(const char *p, const char *m) { if (!fdc_room(p)) return NULL; FILE *f = fopen(p, m); if (f) fdc_add(fileno(f), p); return f; }
static int fdc_fclose(FILE *f) { fdc_del(fileno(f)); return fclose(f); }
static int fdc_open(const char *p, int fl) { if (!fdc_room(p)) return -1; int fd = open(p, fl); if (fd >= 0) fdc_add(fd, p); return fd; }
static int fdc_close(int fd) { fdc_del(fd); return close(fd); }
#define fopen fdc_fopen
#define fclose fdc_fclose
#define open(p, f) fdc_open(p, f)
#define close fdc_close
#endif
