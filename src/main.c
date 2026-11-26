/* main.c - driver for the Mini compiler
 *
 *   minic            < prog.mini > prog.ll   compile to LLVM IR
 *   minic -l         < prog.mini             print tokens (and lexical errors)
 *   minic -t         < prog.mini             print the abstract syntax tree
 *   minic -s         < prog.mini             print symbol tables + annotated AST
 *   minic --opaque-ptr | --typed-ptr         pick the LLVM pointer syntax
 *
 * Diagnostics go to stderr; the exit status is 1 if any error was found.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ast.h"
#include "diag.h"
#include "semantic.h"
#include "codegen.h"
#include "mini.tab.h"

extern int yyparse(void);
extern int yylex(void);
extern Node *ast_root;
extern const char *token_name(int t);

static void free_token_value(int t)
{
    if (t == IDENT || t == INT_LIT || t == FLOAT_LIT || t == STR_LIT) free(yylval.str);
}

static void print_token(int t)
{
    switch (t) {
    case IDENT: case INT_LIT: case FLOAT_LIT:
        printf("%s(%s)\n", token_name(t), yylval.str);
        free(yylval.str);
        break;
    case STR_LIT: {
        printf("STRING(\"");
        for (const char *c = yylval.str; *c; c++) {
            switch (*c) {
            case '\n': fputs("\\n", stdout);  break;
            case '\t': fputs("\\t", stdout);  break;
            case '\r': fputs("\\r", stdout);  break;
            case '\\': fputs("\\\\", stdout); break;
            case '"':  fputs("\\\"", stdout); break;
            default:   putchar(*c);
            }
        }
        printf("\")\n");
        free(yylval.str);
        break;
    }
    default:
        printf("%s\n", token_name(t));
    }
}

int main(int argc, char **argv)
{
    int opt_l = 0, opt_t = 0, opt_s = 0;
    int opaque = 0;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-l")) opt_l = 1;
        else if (!strcmp(argv[i], "-t")) opt_t = 1;
        else if (!strcmp(argv[i], "-s")) opt_s = 1;
        else if (!strcmp(argv[i], "--opaque-ptr")) opaque = 1;
        else if (!strcmp(argv[i], "--typed-ptr")) opaque = 0;
        else {
            fprintf(stderr, "usage: %s [-l | -t | -s] [--opaque-ptr | --typed-ptr] < source\n", argv[0]);
            return 2;
        }
    }

    if (opt_l) {
        int t;
        while ((t = yylex()) != 0) print_token(t);
        return diag_count ? 1 : 0;
    }

    int failed = yyparse();
    if (failed) {
        /* the parser stops at the first syntax error; keep scanning so that
         * lexical errors in the rest of the file are still reported */
        int t;
        while ((t = yylex()) != 0) free_token_value(t);
    }
    if (failed || diag_count) {
        ast_free(ast_root);
        return 1;
    }
    if (opt_t) {
        ast_print(ast_root, 0, stdout);
        ast_free(ast_root);
        return 0;
    }

    int errors = semantic_analyze(ast_root);
    int status = errors ? 1 : 0;

    if (opt_s) {
        semantic_print_tables(stdout);
        ast_print(ast_root, 1, stdout);
    } else if (!errors) {
        codegen_program(ast_root, stdout, opaque);
    }

    semantic_cleanup();
    ast_free(ast_root);
    return status;
}
