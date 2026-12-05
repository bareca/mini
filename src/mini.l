/* mini.l - lexical analysis for the Mini language
 *
 * Two layers live in this file:
 *   1. raw_lex()  - the flex scanner proper (tokens, comments, string escapes)
 *   2. yylex()    - a layout filter that turns line structure into the
 *                   NEWLINE / INDENT / DEDENT tokens the grammar relies on.
 *
 * Only seven words are keywords: and or not if elif else return.
 * Everything else (int, float, string, bool, nil, table, true, false, print,
 * input, ...) is an ordinary identifier that the semantic phase resolves.
 */
%{
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <ctype.h>
#include "ast.h"
#include "diag.h"
#include "mini.tab.h"

#define YY_DECL int raw_lex(void)
#define RAW_NL  9001

static int cur_line = 1, cur_col = 1;   /* position of the next unread char  */
static int tok_line = 1, tok_col = 1;   /* start of the current match         */
static int line_start = 1;              /* no non-blank char seen on this line */
static int line_has_tab = 0;
static int phys_indent = 0;             /* column (0-based) of first non-blank char */
static int cmt_line, cmt_col;           /* where the open comment began       */

static void begin_match(void)
{
    tok_line = cur_line;
    tok_col = cur_col;

    if (line_start) {
        int k = 0;
        while (k < yyleng && (yytext[k] == ' ' || yytext[k] == '\t' || yytext[k] == '\r')) {
            if (yytext[k] == '\t') line_has_tab = 1;
            k++;
        }
        if (k < yyleng && yytext[k] != '\n') {
            phys_indent = cur_col - 1 + k;
            line_start = 0;
            if (line_has_tab) {
                diag_error(cur_line, 1, "tab character in indentation (use spaces)");
                line_has_tab = 0;
            }
        }
    }
    for (int i = 0; i < yyleng; i++) {
        if (yytext[i] == '\n') { cur_line++; cur_col = 1; line_start = 1; line_has_tab = 0; }
        else cur_col++;
    }
}
#define YY_USER_ACTION begin_match();

/* f-strings are desugared into ordinary tokens (see lex_fstring below); the
 * extra tokens wait in this queue and are handed out by raw_lex() first. */
typedef struct { int tok; YYSTYPE val; int line, col; } RawTok;
static RawTok *rq;
static int rq_head, rq_tail, rq_cap;
static int in_fstring;                  /* scanning the inside of {...} */
static int lex_fstring(void);

static int word_or_keyword(void)
{
    static const struct { const char *w; int tok; } kw[] = {
        {"and", AND}, {"or", OR}, {"not", NOT}, {"if", IF},
        {"elif", ELIF}, {"else", ELSE}, {"return", RETURN}
    };
    for (size_t i = 0; i < sizeof kw / sizeof kw[0]; i++)
        if (strcmp(yytext, kw[i].w) == 0) return kw[i].tok;
    yylval.str = strdup(yytext);
    return IDENT;
}

static char *decode_string(void)
{
    char *out = malloc((size_t)yyleng + 1);
    int n = 0;
    for (int i = 1; i < yyleng - 1; i++) {
        char c = yytext[i];
        if (c != '\\') { out[n++] = c; continue; }
        int bs = i;
        char d = yytext[++i];
        switch (d) {
        case 'n':  out[n++] = '\n'; break;
        case 't':  out[n++] = '\t'; break;
        case 'r':  out[n++] = '\r'; break;
        case '\\': out[n++] = '\\'; break;
        case '"':  out[n++] = '"';  break;
        default:
            diag_error(tok_line, tok_col + bs, "invalid escape sequence (\\%c)", d);
        }
    }
    out[n] = '\0';
    return out;
}
%}

%option noyywrap nounput noinput
%x COMMENT FSKIP

ID      [A-Za-z_][A-Za-z0-9_]*
DIGITS  [0-9]+
EXP     [eE][+-]?[0-9]+

/* f"...": literal text, {{ and }} escapes, and {expression} where the
 * expression may contain complete "string literals" but no braces. */
FIN     [^{}"\n]|\"([^"\\\n]|\\.)*\"
FCH     [^"\\\n{}]|\\.|"{{"|"}}"|"{"({FIN})+"}"

%%

    /* tokens produced by an earlier f-string come first */
    if (!in_fstring && rq_head != rq_tail) {
        RawTok *e = &rq[rq_head++];
        yylval = e->val; tok_line = e->line; tok_col = e->col;
        if (rq_head == rq_tail) rq_head = rq_tail = 0;
        return e->tok;
    }

[ \t\r]+                    { /* blanks */ }
"#!".*                      { if (tok_line != 1 || tok_col != 1)      /* shebang line only */
                                  diag_error(tok_line, tok_col, "illegal character (#)"); }
\n                          { return RAW_NL; }

"/*"                        { cmt_line = tok_line; cmt_col = tok_col; BEGIN(COMMENT); }
<COMMENT>"*/"               { BEGIN(INITIAL); }
<COMMENT>[^*\n]+            { }
<COMMENT>\n                 { }
<COMMENT>"*"                { }
<COMMENT><<EOF>>            { diag_error(cmt_line, cmt_col, "unterminated comment");
                              BEGIN(INITIAL); return 0; }

f\"({FCH})*\"                { return lex_fstring(); }
f\"({FCH})*\\?               { diag_error(tok_line, tok_col,
                                  "malformed f-string (unterminated, unmatched or empty braces, or a bad {expression})");
                              BEGIN(FSKIP);                 /* skip up to the closing quote */
                              yylval.str = strdup("");
                              return STR_LIT; }                /* keep the parser in sync */
<FSKIP>[^"\n]*\"             { BEGIN(INITIAL); }
<FSKIP>[^"\n]+              { BEGIN(INITIAL); }
<FSKIP>\n                   { BEGIN(INITIAL); return RAW_NL; }
<FSKIP><<EOF>>              { BEGIN(INITIAL); return 0; }

{ID}                        { return word_or_keyword(); }

{DIGITS}"."{DIGITS}({EXP})? { yylval.str = strdup(yytext); return FLOAT_LIT; }
{DIGITS}{EXP}               { yylval.str = strdup(yytext); return FLOAT_LIT; }
{DIGITS}                    { errno = 0; strtoll(yytext, NULL, 10);
                              if (errno == ERANGE)
                                  diag_error(tok_line, tok_col, "integer literal too large (%s)", yytext);
                              yylval.str = strdup(yytext); return INT_LIT; }

\"([^"\\\n]|\\.)*\"         { yylval.str = decode_string(); return STR_LIT; }
\"([^"\\\n]|\\.)*\\?        { diag_error(tok_line, tok_col, "unterminated string literal"); }

"=="    { return EQ; }
"!="    { return NE; }
"<="    { return LE; }
">="    { return GE; }
"<"     { return LT; }
">"     { return GT; }
"="     { return ASSIGN; }
"+"     { return PLUS; }
"-"     { return MINUS; }
"*"     { return STAR; }
"/"     { return SLASH; }
"%"     { return PERCENT; }
":"     { return COLON; }
","     { return COMMA; }
"."     { return DOT; }
"("     { return LPAR; }
")"     { return RPAR; }
"["     { return LBRACK; }
"]"     { return RBRACK; }
"{"     { return LBRACE; }
"}"     { return RBRACE; }

.       { if (isprint((unsigned char)yytext[0]))
              diag_error(tok_line, tok_col, "illegal character (%c)", yytext[0]);
          else
              diag_error(tok_line, tok_col, "illegal character (0x%02X)", (unsigned char)yytext[0]); }

%%

/* ------------------------------------------------------------------------
 * f-strings
 *
 *   f"Hi {name}, {x + 1:>5}"   ==>   ( "Hi " + string(name) + ", " + format(x + 1, ">5") )
 *
 * Literal parts keep the usual escapes ({{ and }} give literal braces).  The
 * text inside each {...} is scanned by a nested flex buffer, so the tokens
 * carry their real line/column and errors point into the f-string.
 * ---------------------------------------------------------------------- */

static void rq_push(int tok, YYSTYPE val, int line, int col)
{
    if (rq_tail == rq_cap) {
        rq_cap = rq_cap ? rq_cap * 2 : 64;
        rq = realloc(rq, (size_t)rq_cap * sizeof *rq);
    }
    rq[rq_tail].tok = tok;
    rq[rq_tail].val = val;
    rq[rq_tail].line = line;
    rq[rq_tail].col = col;
    rq_tail++;
}
static void rq_plain(int tok, int line, int col)
{
    YYSTYPE v; memset(&v, 0, sizeof v);
    rq_push(tok, v, line, col);
}
static void rq_str(int tok, const char *text, int line, int col)
{
    YYSTYPE v; memset(&v, 0, sizeof v);
    v.str = strdup(text);
    rq_push(tok, v, line, col);
}

/* scan `text` as ordinary Mini tokens and queue them; returns how many */
static int scan_expr(const char *text, int line, int col)
{
    YY_BUFFER_STATE orig = YY_CURRENT_BUFFER;
    YY_BUFFER_STATE sub = yy_scan_bytes(text, (int)strlen(text));
    cur_line = line; cur_col = col;
    line_start = 0; line_has_tab = 0;
    in_fstring = 1;
    int count = 0, t;
    for (;;) {
        memset(&yylval, 0, sizeof yylval);
        t = raw_lex();
        if (t == 0) break;
        if (t == RAW_NL) continue;
        rq_push(t, yylval, tok_line, tok_col);
        count++;
    }
    in_fstring = 0;
    yy_delete_buffer(sub);
    yy_switch_to_buffer(orig);
    return count;
}

/* position of a ':' that starts a format spec (not inside brackets or strings) */
static const char *find_spec_colon(const char *t)
{
    int depth = 0, in_str = 0;
    for (const char *p = t; *p; p++) {
        if (in_str) {
            if (*p == '\\' && p[1]) p++;
            else if (*p == '"') in_str = 0;
            continue;
        }
        if (*p == '"') in_str = 1;
        else if (*p == '(' || *p == '[') depth++;
        else if (*p == ')' || *p == ']') depth--;
        else if (*p == ':' && depth == 0) return p;
    }
    return NULL;
}

typedef struct { int is_expr; char *text; int off; } FSeg;

static void fseg_add(FSeg **v, int *n, int *cap, int is_expr, const char *text, size_t len, int off)
{
    if (*n == *cap) { *cap = *cap ? *cap * 2 : 8; *v = realloc(*v, (size_t)*cap * sizeof **v); }
    (*v)[*n].is_expr = is_expr;
    (*v)[*n].text = malloc(len + 1);
    memcpy((*v)[*n].text, text, len);
    (*v)[*n].text[len] = '\0';
    (*v)[*n].off = off;
    (*n)++;
}

static int lex_fstring(void)
{
    if (in_fstring) {
        diag_error(tok_line, tok_col, "f-strings cannot be nested inside f-string expressions");
        yylval.str = strdup("");
        return STR_LIT;
    }
    int line = tok_line, col = tok_col;
    int end_line = cur_line, end_col = cur_col;
    int save_ls = line_start, save_tab = line_has_tab, save_ind = phys_indent;

    size_t n = (size_t)yyleng - 3;                       /* text between f" and " */
    char *src = malloc(n + 1);
    memcpy(src, yytext + 2, n);
    src[n] = '\0';

    FSeg *segs = NULL; int nseg = 0, cap = 0, has_expr = 0;
    char *lit = malloc(n + 1);
    size_t ln = 0;
    int lit_off = 0;

    for (size_t i = 0; i < n; ) {
        char c = src[i];
        if (c == '\\') {
            char d = src[i + 1];
            switch (d) {
            case 'n': lit[ln++] = '\n'; break;
            case 't': lit[ln++] = '\t'; break;
            case 'r': lit[ln++] = '\r'; break;
            case '\\': lit[ln++] = '\\'; break;
            case '"': lit[ln++] = '"'; break;
            default:  diag_error(line, col + 2 + (int)i, "invalid escape sequence (\\%c)", d);
            }
            i += 2;
        } else if (c == '{' && src[i + 1] == '{') { lit[ln++] = '{'; i += 2;
        } else if (c == '}' && src[i + 1] == '}') { lit[ln++] = '}'; i += 2;
        } else if (c == '{') {
            size_t start = i + 1, j = start;
            int in_str = 0;
            while (j < n) {
                if (in_str) { if (src[j] == '\\') j++; else if (src[j] == '"') in_str = 0; }
                else if (src[j] == '"') in_str = 1;
                else if (src[j] == '}') break;
                j++;
            }
            if (ln) fseg_add(&segs, &nseg, &cap, 0, lit, ln, lit_off);
            ln = 0;
            fseg_add(&segs, &nseg, &cap, 1, src + start, j - start, (int)start);
            has_expr = 1;
            i = j + 1;
            lit_off = (int)i;
        } else {
            lit[ln++] = c;
            i++;
        }
    }
    if (ln || !has_expr) fseg_add(&segs, &nseg, &cap, 0, lit, ln, lit_off);

    int ret;
    if (!has_expr) {                                     /* plain text: an ordinary string */
        yylval.str = strdup(segs[0].text);
        ret = STR_LIT;
    } else {
        rq_plain(LPAR, line, col);
        for (int k = 0; k < nseg; k++) {
            int scol = col + 2 + segs[k].off;
            if (k) rq_plain(PLUS, line, col);
            if (!segs[k].is_expr) { rq_str(STR_LIT, segs[k].text, line, scol); continue; }

            char *body = segs[k].text;
            const char *colon = find_spec_colon(body);
            char *spec = NULL;
            if (colon) { spec = strdup(colon + 1); body[colon - body] = '\0'; }

            rq_str(IDENT, spec ? "format" : "string", line, scol - 1);
            rq_plain(LPAR, line, scol - 1);
            if (scan_expr(body, line, scol) == 0)
                diag_error(line, scol - 1, "empty expression in f-string");
            if (spec) {
                rq_plain(COMMA, line, scol);
                rq_str(STR_LIT, spec, line, scol);
                free(spec);
            }
            rq_plain(RPAR, line, scol);
        }
        rq_plain(RPAR, line, end_col - 1);
        RawTok *e = &rq[rq_head++];
        yylval = e->val; tok_line = e->line; tok_col = e->col;
        if (rq_head == rq_tail) rq_head = rq_tail = 0;
        ret = e->tok;
    }

    for (int k = 0; k < nseg; k++) free(segs[k].text);
    free(segs); free(src); free(lit);
    cur_line = end_line; cur_col = end_col;
    line_start = save_ls; line_has_tab = save_tab; phys_indent = save_ind;
    return ret;
}

/* ------------------------------------------------------------------------
 * Layout filter
 *
 * Rules (Python-like):
 *  - newlines inside (), [] and {} are ignored;
 *  - blank and comment-only lines are ignored;
 *  - when a logical line is indented deeper than the previous one we emit
 *    INDENT *instead of* NEWLINE (so "header INDENT body" is unambiguous);
 *  - at the same level we emit NEWLINE;
 *  - when it is shallower we emit NEWLINE followed by one DEDENT per level
 *    closed;
 *  - at EOF we emit a final NEWLINE and close every open block.
 * ---------------------------------------------------------------------- */

typedef struct { int tok; YYSTYPE val; int line, col; int bol, indent; } QTok;   /* bol: first token on its line */

#define QSIZE 1024
#define MAX_DEPTH 200

static QTok q[QSIZE];
static int qhead = 0, qtail = 0;
static int indents[MAX_DEPTH + 1];
static int sp = 0;                  /* indents[0] == 0 is always present */
static int paren = 0;               /* bracket nesting depth              */
static int paren_line = 0;          /* line of the outermost open bracket */
static int last_raw_line = 0;       /* line of the previous token read from the scanner */
static QTok unread_tok;             /* a token the layout stage must process again (error recovery) */
static int unread_valid = 0;
static int at_line_start = 1;       /* next token begins a logical line   */
static int want_nl = 0;             /* a NEWLINE is owed to the parser    */
static int seen_on_line = 0;        /* current logical line has a token   */
static int nl_line = 1, nl_col = 1; /* where the owed NEWLINE happened    */
static int hit_eof = 0;

static void push(int tok, int line, int col, YYSTYPE v)
{
    if (qtail - qhead >= QSIZE - 1) { fprintf(stderr, "internal error: token queue overflow\n"); exit(2); }
    q[qtail % QSIZE].tok = tok;
    q[qtail % QSIZE].val = v;
    q[qtail % QSIZE].line = line;
    q[qtail % QSIZE].col = col;
    q[qtail % QSIZE].bol = 0;
    q[qtail % QSIZE].indent = 0;
    qtail++;
}
static void push_plain(int tok, int line, int col)
{
    YYSTYPE v; memset(&v, 0, sizeof v);
    push(tok, line, col, v);
}

/* The next token of the layout stream, with no error recovery applied. */
static QTok layout_next(void)
{
    for (;;) {
        if (qhead != qtail) {
            QTok t = q[qhead % QSIZE];
            qhead++;
            return t;
        }
        if (hit_eof) {                       /* parser asked again after EOF */
            QTok t; memset(&t, 0, sizeof t);
            t.tok = 0; t.line = cur_line; t.col = cur_col;
            return t;
        }

        YYSTYPE saved; memset(&yylval, 0, sizeof yylval);
        int t;
        if (unread_valid) {                  /* error recovery: process this token again, as a fresh line start */
            unread_valid = 0;
            t = unread_tok.tok; saved = unread_tok.val;
            tok_line = unread_tok.line; tok_col = unread_tok.col;
            phys_indent = unread_tok.indent;
            last_raw_line = 0;
        } else {
            t = raw_lex();
            saved = yylval;
        }

        if (t == 0) {
            hit_eof = 1;
            if (want_nl || seen_on_line) push_plain(NEWLINE, want_nl ? nl_line : cur_line, want_nl ? nl_col : cur_col);
            want_nl = 0;
            while (sp > 0) { push_plain(DEDENT, cur_line, cur_col); sp--; }
            push_plain(0, cur_line, cur_col);
            continue;
        }
        if (t == RAW_NL) {
            if (paren == 0 && seen_on_line) {
                want_nl = 1; nl_line = tok_line; nl_col = tok_col;
                at_line_start = 1; seen_on_line = 0;
            }
            continue;
        }

        if (at_line_start && paren == 0) {
            int ind = phys_indent;
            if (ind > indents[sp]) {
                if (sp >= MAX_DEPTH) {
                    diag_error(tok_line, tok_col, "blocks nested too deeply");
                } else {
                    indents[++sp] = ind;
                }
                push_plain(INDENT, tok_line, tok_col);
            } else {
                if (want_nl) push_plain(NEWLINE, nl_line, nl_col);
                while (sp > 0 && indents[sp] > ind) { sp--; push_plain(DEDENT, tok_line, tok_col); }
                if (indents[sp] != ind)
                    diag_error(tok_line, tok_col, "inconsistent indentation (does not match any outer block)");
            }
            want_nl = 0;
            at_line_start = 0;
        }
        seen_on_line = 1;

        if (t == LPAR || t == LBRACK || t == LBRACE) { if (paren == 0) paren_line = tok_line; paren++; }
        else if ((t == RPAR || t == RBRACK || t == RBRACE) && paren > 0) paren--;

        push(t, tok_line, tok_col, saved);
        q[(qtail - 1) % QSIZE].bol = (tok_line != last_raw_line);
        q[(qtail - 1) % QSIZE].indent = phys_indent;
        last_raw_line = tok_line;
    }
}

/* ------------------------------------------------------------------------
 * Syntax-error recovery
 *
 * The grammar has `stmt: error NEWLINE` and `top_item: error NEWLINE`.  What
 * the parser cannot do alone is skip tokens safely, because blocks are made of
 * INDENT/DEDENT tokens that must stay balanced.  So after an error the parser
 * calls lex_begin_recovery() and this filter, which sits between the layout
 * stream and the parser, throws tokens away until a safe point:
 *
 *   - a NEWLINE at nesting depth 0 ends a broken simple statement;
 *   - an INDENT ... DEDENT pair (the body of a broken header) is skipped as a
 *     whole, together with any elif/else that belonged to it, and then a
 *     NEWLINE is invented to close the broken statement;
 *   - a DEDENT at depth 0 closes the enclosing block: NEWLINE first, then DEDENT.
 *
 * An unclosed ( [ { is repaired first: the line that follows is treated as a
 * new statement instead of being swallowed by the open bracket.
 * ---------------------------------------------------------------------- */

#define MAX_HOLD 4
static QTok hold[MAX_HOLD];
static int nhold = 0;
static int last_tok = 0, last_line = 1, last_col = 1, last_bol = 0, last_indent = 0;
static char *last_str = NULL;          /* copy of the last token's text, to deliver it a second time */
static int recovering = 0, rec_depth = 0, rec_after_block = 0;
static int stopped = 0;

static void push_hold(QTok t) { if (nhold < MAX_HOLD) hold[nhold++] = t; }

static QTok synth(int tok, int line, int col)
{
    QTok t; memset(&t, 0, sizeof t);
    t.tok = tok; t.line = line; t.col = col;
    return t;
}

static int deliver(QTok t)
{
    yylval = t.val;
    yylloc.first_line = yylloc.last_line = t.line;
    yylloc.first_column = yylloc.last_column = t.col;
    last_tok = t.tok; last_line = t.line; last_col = t.col; last_bol = t.bol; last_indent = t.indent;
    free(last_str);
    last_str = t.val.str ? strdup(t.val.str) : NULL;
    return t.tok;
}

/* An open bracket that was never closed: forget it and let the layout stage
 * handle `t` again as the first token of a new statement. */
static void restart_layout_at(QTok t)
{
    paren = 0;
    unread_tok = t;
    unread_valid = 1;
    want_nl = 1; nl_line = last_line; nl_col = last_col;
    at_line_start = 1;
    seen_on_line = 0;
}

static int is_closer(int k) { return k == RPAR || k == RBRACK || k == RBRACE; }

static int recoveries = 0;                           /* watchdog: bounds the work done in recovery */
static int prev_err_tok = -1, prev_err_line = -1, prev_err_col = -1, same_spot = 0;

void lex_begin_recovery(void)
{
    if (stopped) return;
    int tk = last_tok;

    /* Termination guarantee: the same token failing again and again, or an
     * absurd number of recoveries, ends the parse instead of looping. */
    if (tk == prev_err_tok && last_line == prev_err_line && last_col == prev_err_col) same_spot++;
    else same_spot = 0;
    prev_err_tok = tk; prev_err_line = last_line; prev_err_col = last_col;
    if (++recoveries > 1000 || same_spot >= 2) { stopped = 1; return; }

    /* The offending token starts a line at (or left of) the enclosing block's
     * indentation while a bracket is still open: the bracket was never closed. */
    if (paren > 0 && last_line > paren_line && same_spot == 0 && last_bol && last_indent <= indents[sp] &&
        !is_closer(tk) && tk != INDENT && tk != DEDENT && tk != NEWLINE && tk != 0) {
        QTok again = synth(tk, last_line, last_col);
        again.val.str = last_str;                    /* give the layout stage a fresh copy of the same token */
        last_str = NULL;
        again.bol = 1; again.indent = last_indent;
        restart_layout_at(again);
        recovering = 1; rec_depth = 0; rec_after_block = 0;
        return;
    }
    switch (tk) {
    case NEWLINE: case 0:                            /* already at a safe point (or at the end) */
        break;
    case INDENT:                                     /* a header's body (or a stray indent) starts here */
        recovering = 1; rec_depth = 1; rec_after_block = 0;
        break;
    case DEDENT:
        push_hold(synth(DEDENT, last_line, last_col));
        push_hold(synth(NEWLINE, last_line, last_col));
        break;
    default:
        recovering = 1; rec_depth = 0; rec_after_block = 0;
    }
}

void lex_stop(void) { stopped = 1; }                 /* too many errors: pretend the input ended */

int yylex(void)
{
    for (;;) {
        QTok t;
        if (stopped) return deliver(synth(0, cur_line, cur_col));
        if (nhold) return deliver(hold[--nhold]);

        t = layout_next();
        if (!recovering) return deliver(t);

        int k = t.tok;
        if (paren > 0 && t.line > paren_line && rec_depth == 0 && t.bol && t.indent <= indents[sp] && !is_closer(k) &&
            k != INDENT && k != DEDENT && k != NEWLINE && k != 0) {
            restart_layout_at(t);                    /* unclosed bracket: this token starts a new statement */
            continue;
        }
        if (k == INDENT) { rec_depth++; continue; }
        if (k == DEDENT) {
            if (rec_depth > 0) { if (--rec_depth == 0) rec_after_block = 1; continue; }
            recovering = 0;                          /* this DEDENT closes the block that holds the broken statement */
            push_hold(t);
            return deliver(synth(NEWLINE, t.line, t.col));
        }
        if (rec_after_block) {
            if (k == ELIF || k == ELSE) { rec_after_block = 0; continue; }   /* part of the broken if-chain */
            recovering = 0; rec_after_block = 0;
            push_hold(t);
            return deliver(synth(NEWLINE, t.line, t.col));
        }
        if (k == NEWLINE) {
            if (rec_depth == 0) { recovering = 0; return deliver(t); }
            continue;                                /* end of a statement inside the skipped block */
        }
        if (k == 0) {
            recovering = 0;
            push_hold(t);
            return deliver(synth(NEWLINE, t.line, t.col));
        }
        free(t.val.str);                             /* an ordinary token of the broken statement */
    }
}

/* Name of a token, used by the -l option. */
const char *token_name(int t)
{
    switch (t) {
    case IDENT: return "IDENT";       case INT_LIT: return "INT";
    case FLOAT_LIT: return "FLOAT";   case STR_LIT: return "STRING";
    case AND: return "AND";   case OR: return "OR";     case NOT: return "NOT";
    case IF: return "IF";     case ELIF: return "ELIF"; case ELSE: return "ELSE";
    case RETURN: return "RETURN";
    case PLUS: return "PLUS"; case MINUS: return "MINUS"; case STAR: return "STAR";
    case SLASH: return "SLASH"; case PERCENT: return "PERCENT";
    case EQ: return "EQ"; case NE: return "NE"; case LT: return "LT";
    case LE: return "LE"; case GT: return "GT"; case GE: return "GE";
    case ASSIGN: return "ASSIGN"; case COLON: return "COLON";
    case COMMA: return "COMMA";   case DOT: return "DOT";
    case LPAR: return "LPAR";     case RPAR: return "RPAR";
    case LBRACK: return "LBRACK"; case RBRACK: return "RBRACK";
    case LBRACE: return "LBRACE"; case RBRACE: return "RBRACE";
    case NEWLINE: return "NEWLINE"; case INDENT: return "INDENT"; case DEDENT: return "DEDENT";
    default: return "?";
    }
}
