#include "coop_log.h"
#include <windows.h>
#include <stdio.h>

static CRITICAL_SECTION g_log_cs;
static FILE *g_log_fp = NULL;
static int g_log_ready = 0;

void coop_log_init(const char *path) {
    if (g_log_ready) return;
    InitializeCriticalSection(&g_log_cs);
    g_log_fp = fopen(path, "w");
    g_log_ready = 1;
    coop_log("odyssey-recomp-coop log initialized (PID %lu)", (unsigned long)GetCurrentProcessId());
}

void coop_log_close(void) {
    if (!g_log_ready) return;
    EnterCriticalSection(&g_log_cs);
    if (g_log_fp) {
        fflush(g_log_fp);
        fclose(g_log_fp);
        g_log_fp = NULL;
    }
    LeaveCriticalSection(&g_log_cs);
}

void coop_log(const char *fmt, ...) {
    if (!g_log_ready || !g_log_fp) return;
    EnterCriticalSection(&g_log_cs);
    if (g_log_fp) {
        SYSTEMTIME st;
        GetLocalTime(&st);
        fprintf(g_log_fp, "[%02u:%02u:%02u.%03u] ",
                st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
        va_list ap;
        va_start(ap, fmt);
        vfprintf(g_log_fp, fmt, ap);
        va_end(ap);
        fputc('\n', g_log_fp);
        fflush(g_log_fp);
    }
    LeaveCriticalSection(&g_log_cs);
}
