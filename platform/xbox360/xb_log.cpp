// HarissaDS - the log file, written by its own thread (xb_log.h).
#include "xb_log.h"

#include <xtl.h>

#include <stdio.h>
#include <string.h>

#include "../../core/common/hds_log.h"

#define RING 65536
#define LOG_CPU 3   // hardware thread (the rasterizer's third helper's: this one mostly waits for the disk)

static FILE *s_file;
static char s_ring[RING];
static unsigned s_in, s_out, s_done;   // bytes ever queued / taken by the writer / on the disk
static CRITICAL_SECTION s_cs;
static HANDLE s_wake, s_thread;
static volatile int s_quit;
static double s_worst;

static void write_out(const char *p, unsigned n)
{
    LARGE_INTEGER a, b, f;
    double ms;
    QueryPerformanceCounter(&a);
    fwrite(p, 1, n, s_file);   // text mode: \n becomes CR LF
    fflush(s_file);
    QueryPerformanceCounter(&b);
    QueryPerformanceFrequency(&f);
    ms = (double)(b.QuadPart - a.QuadPart) * 1000.0 / (double)f.QuadPart;
    EnterCriticalSection(&s_cs);
    if (ms > s_worst) s_worst = ms;
    LeaveCriticalSection(&s_cs);
}

static DWORD WINAPI writer(LPVOID)
{
    static char part[RING];
    for (;;)
    {
        unsigned n, at, first;
        EnterCriticalSection(&s_cs);
        n = s_in - s_out;
        at = s_out % RING;
        first = n < RING - at ? n : RING - at;
        memcpy(part, s_ring + at, first);
        memcpy(part + first, s_ring, n - first);
        s_out += n;
        LeaveCriticalSection(&s_cs);
        if (n)
        {
            write_out(part, n);
            EnterCriticalSection(&s_cs);
            s_done += n;
            LeaveCriticalSection(&s_cs);
            continue;
        }
        if (s_quit) return 0;
        WaitForSingleObject(s_wake, INFINITE);
    }
}

void xb_log_open(const char *path, const char *fallback)
{
    s_file = fopen(path, "w");
    if (!s_file && fallback) s_file = fopen(fallback, "w");
    if (!s_file) return;
    InitializeCriticalSection(&s_cs);
    s_wake = CreateEvent(0, FALSE, FALSE, 0);
    s_quit = 0;
    if (s_wake) s_thread = CreateThread(0, 64 * 1024, writer, 0, CREATE_SUSPENDED, 0);
    if (s_thread)
    {
        XSetThreadProcessor(s_thread, LOG_CPU);
        ResumeThread(s_thread);
    }
}

void xb_log_flush(void)
{
    unsigned want;
    if (!s_file || !s_thread) return;
    EnterCriticalSection(&s_cs);
    want = s_in;
    LeaveCriticalSection(&s_cs);
    for (;;)
    {
        int there;
        EnterCriticalSection(&s_cs);
        there = (int)(s_done - want) >= 0;
        LeaveCriticalSection(&s_cs);
        if (there) return;
        SetEvent(s_wake);
        Sleep(1);
    }
}

void xb_log_line(int level, const char *line)
{
    unsigned n = (unsigned)strlen(line), i;
    if (!s_file) return;
    if (!s_thread)   // no writer: as before, at once
    {
        fputs(line, s_file);
        fputs("\n", s_file);
        fflush(s_file);
        return;
    }
    if (n > RING / 4) n = RING / 4;
    for (;;)
    {
        EnterCriticalSection(&s_cs);
        if (RING - (s_in - s_out) > n) break;
        LeaveCriticalSection(&s_cs);   // full: nothing is dropped, wait for the writer
        SetEvent(s_wake);
        Sleep(1);
    }
    for (i = 0; i < n; i++) s_ring[(s_in + i) % RING] = line[i];
    s_ring[(s_in + n) % RING] = '\n';
    s_in += n + 1;
    LeaveCriticalSection(&s_cs);
    SetEvent(s_wake);
    if (level == HDS_LOG_ERROR) xb_log_flush();   // what comes before a crash
}

double xb_log_worst_ms(void)
{
    double ms;
    if (!s_file || !s_thread) return 0;
    EnterCriticalSection(&s_cs);
    ms = s_worst;
    s_worst = 0;
    LeaveCriticalSection(&s_cs);
    return ms;
}

void xb_log_close(void)
{
    if (!s_file) return;
    if (s_thread)
    {
        s_quit = 1;
        SetEvent(s_wake);
        WaitForSingleObject(s_thread, INFINITE);
        CloseHandle(s_thread);
        CloseHandle(s_wake);
        s_thread = 0;
    }
    fclose(s_file);
    s_file = 0;
}
