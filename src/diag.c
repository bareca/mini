#include <stdarg.h>
#include <stdio.h>
#include "diag.h"

int diag_count = 0;
int diag_last_line = 0;

/* All diagnostics go to stderr so that stdout stays clean for LLVM IR. */
void diag_error(int line, int col, const char *fmt, ...)
{
    va_list ap;
    fprintf(stderr, "Line %d, column %d: ", line, col);
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    diag_count++;
    diag_last_line = line;
}
