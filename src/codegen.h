/* codegen.h - LLVM IR generation */
#ifndef MINI_CODEGEN_H
#define MINI_CODEGEN_H

#include <stdio.h>
#include "ast.h"

/* Emits textual LLVM IR for a semantically valid program.
 * opaque_ptrs = 0: typed pointers (i8*, i64*)  - LLVM <= 16, e.g. the v7 used in class
 * opaque_ptrs = 1: opaque pointers (ptr)       - LLVM >= 15 (mandatory from 17) */
void codegen_program(Node *program, FILE *out, int opaque_ptrs);

#endif
