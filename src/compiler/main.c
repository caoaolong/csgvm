#include "compiler.h"
#include <stdio.h>
#include <string.h>

static void usage(const char *prog) {
    fprintf(stderr,
            "usage: %s <source.java> [-o output.class] [--ir] [--ast]\n"
            "  --ir   同时导出 IR 树的 JSON（与 .class 同名，后缀改为 .ir.json）\n"
            "  --ast  同时导出 AST 树的 JSON（与 .class 同名，后缀改为 .ast.json）\n",
            prog);
}

int main(int argc, char **argv) {
    const char *src = NULL;
    const char *out = NULL;
    int dump_ir = 0;
    int dump_ast = 0;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            usage(argv[0]);
            return 0;
        } else if (strcmp(argv[i], "-o") == 0) {
            if (i + 1 >= argc) {
                usage(argv[0]);
                return 1;
            }
            out = argv[++i];
        } else if (strcmp(argv[i], "--ir") == 0) {
            dump_ir = 1;
        } else if (strcmp(argv[i], "--ast") == 0) {
            dump_ast = 1;
        } else if (!src) {
            src = argv[i];
        } else {
            usage(argv[0]);
            return 1;
        }
    }

    if (!src) {
        usage(argv[0]);
        return 1;
    }
    return compile_source_to_class(src, out, dump_ir, dump_ast) == 0 ? 0 : 1;
}
