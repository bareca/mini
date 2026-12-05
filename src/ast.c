#include <stdlib.h>
#include <string.h>
#include "ast.h"

static const char *kind_names[] = {
    "Program", "FuncDecl", "Param", "Type",
    "VarDecl", "Assign", "If", "Return", "ExprStmt", "Block",
    "IntLit", "FloatLit", "StrLit", "True", "False", "Nil", "Ident",
    "Call", "Index", "Field", "Slice", "Method", "Table", "Entry", "Kwarg",
    "Or", "And", "Not", "Eq", "Ne", "Lt", "Le", "Gt", "Ge",
    "Add", "Sub", "Mul", "Div", "Mod", "Neg"
};

static const char *type_names[] = {
    "undef", "int", "float", "string", "bool", "nil", "table", "any", "file"
};

const char *kind_name(NodeKind k) { return kind_names[k]; }
const char *type_name(Type t)     { return type_names[t]; }
int is_numeric(Type t)            { return t == TY_INT || t == TY_FLOAT; }
int is_expr_kind(NodeKind k)      { return k >= N_INT && k <= N_NEG && k != N_ENTRY && k != N_KWARG; }

Node *node_new(NodeKind kind, int line, int col)
{
    Node *n = calloc(1, sizeof *n);
    if (!n) { perror("calloc"); exit(2); }
    n->kind = kind;
    n->line = line;
    n->col = col;
    n->type = TY_UNDEF;
    n->optype = TY_UNDEF;
    return n;
}

Node *node_text(NodeKind kind, int line, int col, char *text)
{
    Node *n = node_new(kind, line, col);
    n->text = text;
    return n;
}

Node *list_append(Node *head, Node *n)
{
    if (!head) return n;
    Node *p = head;
    while (p->next) p = p->next;
    p->next = n;
    return head;
}

void ast_free(Node *n)
{
    while (n) {
        Node *next = n->next;
        free(n->text);
        ast_free(n->a);
        ast_free(n->b);
        ast_free(n->c);
        ast_free(n->list);
        free(n);
        n = next;
    }
}

/* ---------------------------------------------------------------- printing */

static void print_escaped(FILE *out, const char *s)
{
    for (; *s; s++) {
        switch (*s) {
        case '\n': fputs("\\n", out);  break;
        case '\t': fputs("\\t", out);  break;
        case '\r': fputs("\\r", out);  break;
        case '\\': fputs("\\\\", out); break;
        case '"':  fputs("\\\"", out); break;
        default:   fputc(*s, out);
        }
    }
}

static void print_node(const Node *n, int depth, int annotated, FILE *out);

static void print_list(const Node *n, int depth, int annotated, FILE *out)
{
    for (; n; n = n->next) print_node(n, depth, annotated, out);
}

static void print_node(const Node *n, int depth, int annotated, FILE *out)
{
    for (int i = 0; i < depth; i++) fputs("..", out);
    fputs(kind_name(n->kind), out);

    switch (n->kind) {
    case N_FUNC: case N_PARAM: case N_TYPE: case N_VARDECL:
    case N_IDENT: case N_CALL: case N_FIELD: case N_METHOD: case N_KWARG:
    case N_INT: case N_FLOAT:
        if (n->text) fprintf(out, "(%s)", n->text);
        break;
    case N_STRING:
        fputs("(\"", out); print_escaped(out, n->text); fputs("\")", out);
        break;
    default:
        break;
    }

    if (annotated && is_expr_kind(n->kind)) {
        if (n->kind == N_CALL && n->sym == NULL && n->type == TY_UNDEF)
            fputs(" - undef", out);
        else
            fprintf(out, " - %s", type_name(n->type));
    }
    fputc('\n', out);

    if (n->kind == N_FUNC) {
        print_list(n->list, depth + 1, annotated, out);
        if (n->a) print_node(n->a, depth + 1, annotated, out);
        if (n->b) print_node(n->b, depth + 1, annotated, out);
        return;
    }
    if (n->kind == N_SLICE) {                   /* show omitted bounds explicitly */
        print_node(n->a, depth + 1, annotated, out);
        const Node *bound[2] = { n->b, n->c };
        for (int i = 0; i < 2; i++) {
            if (bound[i]) { print_node(bound[i], depth + 1, annotated, out); continue; }
            for (int d = 0; d < depth + 1; d++) fputs("..", out);
            fputs("Omitted\n", out);
        }
        if (n->list) print_node(n->list, depth + 1, annotated, out);      /* the step, if any */
        return;
    }
    if (n->a) print_node(n->a, depth + 1, annotated, out);
    if (n->b) print_node(n->b, depth + 1, annotated, out);
    if (n->c) print_node(n->c, depth + 1, annotated, out);
    print_list(n->list, depth + 1, annotated, out);
}

void ast_print(const Node *root, int annotated, FILE *out)
{
    if (root) print_node(root, 0, annotated, out);
}
