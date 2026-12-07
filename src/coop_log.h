#pragma once
#include <stdarg.h>

void coop_log_init(const char *path);
void coop_log_close(void);
void coop_log(const char *fmt, ...);
