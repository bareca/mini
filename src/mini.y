/* mini.y - syntax analysis for the Mini language
 *
 * Grammar sketch (layout tokens NEWLINE / INDENT / DEDENT come from mini.l):
 *
 *   program   : { func_def | global_decl NEWLINE }
 *   func_def  : IDENT '(' [params] ')' [':' IDENT] block
 *   block     : INDENT stmt+ DEDENT
 *   stmt      : simple NEWLINE | if_stmt
 *   simple    : IDENT ':' IDENT '=' expr     (typed declaration)
 *             | expr '=' expr                (assignment / table declaration)
 *             | call | RETURN [expr]
 *   if_stmt   : 'if' expr block { 'elif' expr block } [ 'else' block ]
 *   expr      : ... | expr '[' [expr] ':' [expr] [':' [expr]] ']'   (slice, optional step)
 *             | expr '.' IDENT '(' [args] ')'              (string method)
 *
 * After a syntax error the parser resynchronises at the next statement (or
 * top-level item), so several errors are reported in one run; see
 * lex_begin_recovery() in mini.l for how the INDENT/DEDENT structure is kept
 * balanced.
 */
%{
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ast.h"
#include "diag.h"

int yylex(void);
void yyerror(const char *msg);
void lex_begin_recovery(void);          /* mini.l: skip to a safe point after a syntax error */
void lex_stop(void);                    /* mini.l: stop reading (too many errors) */

#define MAX_ERRORS 25

/* Print token aliases without bison's extra surrounding double quotes. */
static size_t tname_copy(char *res, const char *str)
{
    size_t n = strlen(str);
    if (n >= 2 && str[0] == '"' && str[n - 1] == '"') { str++; n -= 2; }
    if (res) { memcpy(res, str, n); res[n] = '\0'; }
    return n;
}
#define yytnamerr(res, str) tname_copy(res, str)

Node *ast_root = NULL;

static Node *mk_type(char *name, int line, int col)
{
    return node_text(N_TYPE, line, col, name);
}

static int is_lvalue(const Node *n)
{
    return n->kind == N_IDENT || n->kind == N_INDEX || n->kind == N_FIELD;
}

static Node *binop(NodeKind k, int line, int col, Node *l, Node *r)
{
    Node *n = node_new(k, line, col);
    n->a = l;
    n->b = r;
    return n;
}
%}

%define parse.error verbose
%locations

%union {
    char *str;
    Node *node;
}

%token <str> IDENT     "identifier"
%token <str> INT_LIT   "integer literal"
%token <str> FLOAT_LIT "float literal"
%token <str> STR_LIT   "string literal"
%token AND "'and'" OR "'or'" NOT "'not'"
%token IF "'if'" ELIF "'elif'" ELSE "'else'" RETURN "'return'"
%token PLUS "'+'" MINUS "'-'" STAR "'*'" SLASH "'/'" PERCENT "'%'"
%token EQ "'=='" NE "'!='" LT "'<'" LE "'<='" GT "'>'" GE "'>='"
%token ASSIGN "'='" COLON "':'" COMMA "','" DOT "'.'"
%token LPAR "'('" RPAR "')'" LBRACK "'['" RBRACK "']'" LBRACE "'{'" RBRACE "'}'"
%token NEWLINE "end of line" INDENT "indent" DEDENT "dedent"

%type <node> program top_items top_item global_decl func_def
%type <node> params_opt params param ret_opt block stmts stmt simple_stmt
%type <node> if_stmt else_part expr opt_expr call args_opt args arg table entries entry

%destructor { free($$); } <str>
%destructor { ast_free($$); } <node>

%left OR
%left AND
%right NOT
%nonassoc EQ NE LT LE GT GE
%left PLUS MINUS
%left STAR SLASH PERCENT
%right UMINUS
%left LBRACK DOT

%start program

%%

program
    : top_items                         { ast_root = $1; $$ = NULL; }
    ;

top_items
    : %empty                            { $$ = node_new(N_PROGRAM, 1, 1); }
    | top_items top_item                { $1->list = list_append($1->list, $2); $$ = $1; }
    ;

top_item
    : func_def
    | global_decl NEWLINE               { $$ = $1; }
    | error NEWLINE                     /* recovery: drop the broken item, keep parsing */
        { $$ = node_new(N_BLOCK, @1.first_line, @1.first_column); yyerrok; }
    ;

global_decl
    : IDENT COLON IDENT ASSIGN expr
        { $$ = node_text(N_VARDECL, @1.first_line, @1.first_column, $1);
          $$->a = mk_type($3, @3.first_line, @3.first_column);
          $$->b = $5; }
    | IDENT ASSIGN expr
        { $$ = node_text(N_VARDECL, @1.first_line, @1.first_column, $1);
          $$->b = $3; }
    ;

func_def
    : IDENT LPAR params_opt RPAR ret_opt block
        { $$ = node_text(N_FUNC, @1.first_line, @1.first_column, $1);
          $$->list = $3; $$->a = $5; $$->b = $6; }
    ;

params_opt
    : %empty                            { $$ = NULL; }
    | params                            { $$ = $1; }
    ;

params
    : param                             { $$ = $1; }
    | params COMMA param                { $$ = list_append($1, $3); }
    ;

param
    : IDENT COLON IDENT
        { $$ = node_text(N_PARAM, @1.first_line, @1.first_column, $1);
          $$->a = mk_type($3, @3.first_line, @3.first_column); }
    | IDENT
        { $$ = node_text(N_PARAM, @1.first_line, @1.first_column, $1); }
    ;

ret_opt
    : %empty                            { $$ = NULL; }
    | COLON IDENT                       { $$ = mk_type($2, @2.first_line, @2.first_column); }
    ;

block
    : INDENT stmts DEDENT               { $$ = $2; }
    ;

stmts
    : stmt
        { $$ = node_new(N_BLOCK, $1->line, $1->col); $$->list = $1; }
    | stmts stmt
        { $1->list = list_append($1->list, $2); $$ = $1; }
    ;

stmt
    : simple_stmt NEWLINE               { $$ = $1; }
    | if_stmt                           { $$ = $1; }
    | error NEWLINE                     /* recovery: drop the broken statement, keep parsing */
        { $$ = node_new(N_BLOCK, @1.first_line, @1.first_column); yyerrok; }
    ;

simple_stmt
    : IDENT COLON IDENT ASSIGN expr
        { $$ = node_text(N_VARDECL, @1.first_line, @1.first_column, $1);
          $$->a = mk_type($3, @3.first_line, @3.first_column);
          $$->b = $5; }
    | expr ASSIGN expr
        { if (!is_lvalue($1)) {
              diag_error($1->line, $1->col, "syntax error: cannot assign to this expression");
              ast_free($1); ast_free($3);
              $$ = node_new(N_BLOCK, @2.first_line, @2.first_column);     /* the statement itself is complete */
          } else {
              $$ = node_new(N_ASSIGN, @2.first_line, @2.first_column);
              $$->a = $1; $$->b = $3;
          } }
    | expr
        { if ($1->kind != N_CALL && $1->kind != N_METHOD) {
              diag_error($1->line, $1->col, "syntax error: only calls can be used as statements");
              $$ = node_new(N_BLOCK, $1->line, $1->col);
              ast_free($1);
          } else {
              $$ = node_new(N_EXPRSTMT, $1->line, $1->col); $$->a = $1;
          } }
    | RETURN
        { $$ = node_new(N_RETURN, @1.first_line, @1.first_column); }
    | RETURN expr
        { $$ = node_new(N_RETURN, @1.first_line, @1.first_column); $$->a = $2; }
    ;

if_stmt
    : IF expr block else_part
        { $$ = node_new(N_IF, @1.first_line, @1.first_column);
          $$->a = $2; $$->b = $3; $$->c = $4; }
    ;

else_part
    : %empty                            { $$ = NULL; }
    | ELIF expr block else_part
        { $$ = node_new(N_IF, @1.first_line, @1.first_column);
          $$->flag = 1; $$->a = $2; $$->b = $3; $$->c = $4; }
    | ELSE block                        { $$ = $2; }
    ;

expr
    : INT_LIT
        { $$ = node_text(N_INT, @1.first_line, @1.first_column, $1);
          $$->ival = strtoll($1, NULL, 10); }
    | FLOAT_LIT
        { $$ = node_text(N_FLOAT, @1.first_line, @1.first_column, $1);
          $$->fval = strtod($1, NULL); }
    | STR_LIT                           { $$ = node_text(N_STRING, @1.first_line, @1.first_column, $1); }
    | IDENT                             { $$ = node_text(N_IDENT, @1.first_line, @1.first_column, $1); }
    | call                              { $$ = $1; }
    | table                             { $$ = $1; }
    | LPAR expr RPAR                    { $$ = $2; }
    | expr OR expr                      { $$ = binop(N_OR,  @2.first_line, @2.first_column, $1, $3); }
    | expr AND expr                     { $$ = binop(N_AND, @2.first_line, @2.first_column, $1, $3); }
    | NOT expr
        { $$ = node_new(N_NOT, @1.first_line, @1.first_column); $$->a = $2; }
    | expr EQ expr                      { $$ = binop(N_EQ, @2.first_line, @2.first_column, $1, $3); }
    | expr NE expr                      { $$ = binop(N_NE, @2.first_line, @2.first_column, $1, $3); }
    | expr LT expr                      { $$ = binop(N_LT, @2.first_line, @2.first_column, $1, $3); }
    | expr LE expr                      { $$ = binop(N_LE, @2.first_line, @2.first_column, $1, $3); }
    | expr GT expr                      { $$ = binop(N_GT, @2.first_line, @2.first_column, $1, $3); }
    | expr GE expr                      { $$ = binop(N_GE, @2.first_line, @2.first_column, $1, $3); }
    | expr PLUS expr                    { $$ = binop(N_ADD, @2.first_line, @2.first_column, $1, $3); }
    | expr MINUS expr                   { $$ = binop(N_SUB, @2.first_line, @2.first_column, $1, $3); }
    | expr STAR expr                    { $$ = binop(N_MUL, @2.first_line, @2.first_column, $1, $3); }
    | expr SLASH expr                   { $$ = binop(N_DIV, @2.first_line, @2.first_column, $1, $3); }
    | expr PERCENT expr                 { $$ = binop(N_MOD, @2.first_line, @2.first_column, $1, $3); }
    | MINUS expr %prec UMINUS
        { $$ = node_new(N_NEG, @1.first_line, @1.first_column); $$->a = $2; }
    | expr LBRACK expr RBRACK           { $$ = binop(N_INDEX, @2.first_line, @2.first_column, $1, $3); }
    | expr LBRACK opt_expr COLON opt_expr RBRACK
        { $$ = node_new(N_SLICE, @2.first_line, @2.first_column);
          $$->a = $1; $$->b = $3; $$->c = $5; }
    | expr LBRACK opt_expr COLON opt_expr COLON opt_expr RBRACK
        { $$ = node_new(N_SLICE, @2.first_line, @2.first_column);
          $$->a = $1; $$->b = $3; $$->c = $5; $$->list = $7;   /* list = the step */ }
    | expr DOT IDENT LPAR args_opt RPAR
        { $$ = node_text(N_METHOD, @3.first_line, @3.first_column, $3);
          $$->a = $1; $$->list = $5; }
    | expr DOT IDENT
        { $$ = node_text(N_FIELD, @3.first_line, @3.first_column, $3); $$->a = $1; }
    ;

opt_expr
    : %empty                            { $$ = NULL; }
    | expr                              { $$ = $1; }
    ;

call
    : IDENT LPAR args_opt RPAR
        { $$ = node_text(N_CALL, @1.first_line, @1.first_column, $1); $$->list = $3; }
    ;

args_opt
    : %empty                            { $$ = NULL; }
    | args                              { $$ = $1; }
    ;

args
    : arg                               { $$ = $1; }
    | args COMMA arg                    { $$ = list_append($1, $3); }
    ;

arg
    : expr                              { $$ = $1; }
    | IDENT ASSIGN expr                 /* keyword argument: print("x", end="") */
        { $$ = node_text(N_KWARG, @1.first_line, @1.first_column, $1); $$->a = $3; }
    ;

table
    : LBRACE RBRACE                     { $$ = node_new(N_TABLE, @1.first_line, @1.first_column); }
    | LBRACE entries RBRACE             { $$ = node_new(N_TABLE, @1.first_line, @1.first_column); $$->list = $2; }
    | LBRACE entries COMMA RBRACE       { $$ = node_new(N_TABLE, @1.first_line, @1.first_column); $$->list = $2; }
    ;

entries
    : entry                             { $$ = $1; }
    | entries COMMA entry               { $$ = list_append($1, $3); }
    ;

entry
    : expr
        { $$ = node_new(N_ENTRY, $1->line, $1->col); $$->b = $1; }
    | IDENT ASSIGN expr
        { $$ = node_new(N_ENTRY, @1.first_line, @1.first_column);
          $$->a = node_text(N_STRING, @1.first_line, @1.first_column, $1);
          $$->b = $3; }
    | LBRACK expr RBRACK ASSIGN expr
        { $$ = node_new(N_ENTRY, @1.first_line, @1.first_column);
          $$->a = $2; $$->b = $5; }
    ;

%%

static int gave_up = 0;

void yyerror(const char *msg)
{
    if (gave_up) return;                       /* the artificial end of input after "too many errors" */
    /* A lexical error on the same line usually caused this one: stay quiet. */
    if (!(diag_count > 0 && diag_last_line == yylloc.first_line))
        diag_error(yylloc.first_line, yylloc.first_column, "%s", msg);
    if (diag_count >= MAX_ERRORS) {
        fprintf(stderr, "Too many errors (%d), giving up\n", MAX_ERRORS);
        gave_up = 1;
        lex_stop();
        return;
    }
    lex_begin_recovery();                      /* the parser now pops to an `error NEWLINE` rule */
}
