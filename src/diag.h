/* diag.h - shared diagnostics (lexical, syntax, semantic errors) */
#ifndef MINI_DIAG_H
#define MINI_DIAG_H

extern int diag_count;                       /* number of errors reported so far */
extern int diag_last_line;                   /* line of the most recent error     */
void diag_error(int line, int col, const char *fmt, ...);

#endif
