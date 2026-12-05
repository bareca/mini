/* ast.h - abstract syntax tree for the Mini language */
#ifndef MINI_AST_H
#define MINI_AST_H

#include <stdint.h>
#include <stdio.h>

/* Static types.  TY_ANY is internal: it is the type of table elements and is
 * checked at run time when it flows into a typed context.  TY_UNDEF is the
 * error pseudo-type used to avoid cascading diagnostics. */
typedef enum {
    TY_UNDEF, TY_INT, TY_FLOAT, TY_STRING, TY_BOOL, TY_NIL, TY_TABLE, TY_ANY, TY_FILE
} Type;

typedef enum {
    /* structure */
    N_PROGRAM, N_FUNC, N_PARAM, N_TYPE,
    /* statements */
    N_VARDECL, N_ASSIGN, N_IF, N_RETURN, N_EXPRSTMT, N_BLOCK,
    /* expressions */
    N_INT, N_FLOAT, N_STRING, N_TRUE, N_FALSE, N_NIL, N_IDENT,
    N_CALL, N_INDEX, N_FIELD, N_SLICE, N_METHOD, N_TABLE, N_ENTRY, N_KWARG,
    N_OR, N_AND, N_NOT, N_EQ, N_NE, N_LT, N_LE, N_GT, N_GE,
    N_ADD, N_SUB, N_MUL, N_DIV, N_MOD, N_NEG
} NodeKind;

struct Symbol;

/*  Child layout per kind
 *  PROGRAM  list = top-level items (FUNC | VARDECL)
 *  FUNC     text = name, list = PARAMs, a = TYPE (return, may be NULL), b = BLOCK
 *  PARAM    text = name, a = TYPE (may be NULL => table)
 *  VARDECL  text = name, a = TYPE (may be NULL => table), b = initializer
 *  ASSIGN   a = target (IDENT | INDEX | FIELD), b = value;  flag = 1 if it declared a table
 *  IF       a = condition, b = BLOCK, c = BLOCK | IF | NULL;  flag = 1 for 'elif'
 *  RETURN   a = value or NULL
 *  EXPRSTMT a = CALL
 *  BLOCK    list = statements
 *  CALL     text = callee, list = arguments
 *  INDEX    a = base, b = key          FIELD  a = base, text = field name
 *  SLICE    a = base, b = start or NULL, c = end or NULL, list = step or NULL   (strings and tables)
 *  METHOD   a = receiver, text = method name, list = arguments  (string methods)
 *  TABLE    list = ENTRYs              ENTRY  a = key (NULL if positional), b = value
 *  KWARG    text = keyword, a = value   (keyword arguments, after the positional ones: print("x", end=""))
 *  binary   a, b                       unary  a
 */
typedef struct Node {
    NodeKind kind;
    int line, col;          /* position of the "interesting" token of the node */
    char *text;             /* identifier / literal text / type name           */
    int64_t ival;
    double fval;
    Type type;              /* static type of an expression (semantic)         */
    Type optype;            /* type operands are evaluated / compared at       */
    int flag;
    struct Symbol *sym;     /* resolved symbol (semantic)                      */
    struct Node *a, *b, *c;
    struct Node *list;      /* head of a variable-length child list            */
    struct Node *next;      /* next sibling when this node lives in a list     */
} Node;

Node *node_new(NodeKind kind, int line, int col);
Node *node_text(NodeKind kind, int line, int col, char *text); /* takes ownership of text */
Node *list_append(Node *head, Node *n);                       /* returns the head */
void  ast_free(Node *n);                                      /* frees n and all its siblings */
void  ast_print(const Node *root, int annotated, FILE *out);

const char *type_name(Type t);
const char *kind_name(NodeKind k);
int  is_numeric(Type t);
int  is_expr_kind(NodeKind k);

#endif
