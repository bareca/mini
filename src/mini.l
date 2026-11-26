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
%x COMMENT

ID      [A-Za-z_][A-Za-z0-9_]*
DIGITS  [0-9]+
EXP     [eE][+-]?[0-9]+

%%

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

typedef struct { int tok; YYSTYPE val; int line, col; } QTok;

#define QSIZE 1024
#define MAX_DEPTH 200

static QTok q[QSIZE];
static int qhead = 0, qtail = 0;
static int indents[MAX_DEPTH + 1];
static int sp = 0;                  /* indents[0] == 0 is always present */
static int paren = 0;               /* bracket nesting depth              */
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
    qtail++;
}
static void push_plain(int tok, int line, int col)
{
    YYSTYPE v; memset(&v, 0, sizeof v);
    push(tok, line, col, v);
}

int yylex(void)
{
    for (;;) {
        if (qhead != qtail) {
            QTok *t = &q[qhead % QSIZE];
            qhead++;
            yylval = t->val;
            yylloc.first_line = yylloc.last_line = t->line;
            yylloc.first_column = yylloc.last_column = t->col;
            return t->tok;
        }
        if (hit_eof) {                       /* parser asked again after EOF */
            yylloc.first_line = yylloc.last_line = cur_line;
            yylloc.first_column = yylloc.last_column = cur_col;
            return 0;
        }

        YYSTYPE saved; memset(&yylval, 0, sizeof yylval);
        int t = raw_lex();
        saved = yylval;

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

        if (t == LPAR || t == LBRACK || t == LBRACE) paren++;
        else if ((t == RPAR || t == RBRACK || t == RBRACE) && paren > 0) paren--;

        push(t, tok_line, tok_col, saved);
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
