#include "compiler.h"
#include <stdio.h>
#include <string.h>

static void usage(const char *prog) {
    fprintf(stderr,
            "usage: %s [-cp classpath] <source.java> [-o output.class] [-d outdir] [--ir] [--ast] [--class]\n"
            "  -cp     类路径（目录列表；Windows 用 ';'，Unix 用 ':'），默认 \".\"\n"
            "  -o      主类输出文件；一个文件里有多个类时，其余类写到同目录的 <类名>.class\n"
            "  -d      输出目录：所有类都写成 <目录>/<类名>.class（与 javac -d 一致）\n"
            "  --ir    同时导出 IR 树的 JSON（与 .class 同名，后缀改为 .ir.json）\n"
            "  --ast   同时导出 AST 树的 JSON（与 .class 同名，后缀改为 .ast.json）\n"
            "  --class 同时导出 ClassFile 的 JSON（与 .class 同名，后缀改为 .class.json）\n",
            prog);
}

int main(int argc, char **argv) {
    const char *src = NULL;
    const char *out = NULL;
    const char *out_dir = NULL;
    const char *classpath = ".";
    int dump_ir = 0;
    int dump_ast = 0;
    int dump_class = 0;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            usage(argv[0]);
            return 0;
        } else if (strcmp(argv[i], "-cp") == 0 || strcmp(argv[i], "-classpath") == 0) {
            if (i + 1 >= argc) {
                usage(argv[0]);
                return 1;
            }
            classpath = argv[++i];
        } else if (strcmp(argv[i], "-o") == 0) {
            if (i + 1 >= argc) {
                usage(argv[0]);
                return 1;
            }
            out = argv[++i];
        } else if (strcmp(argv[i], "-d") == 0) {
            if (i + 1 >= argc) {
                usage(argv[0]);
                return 1;
            }
            out_dir = argv[++i];
        } else if (strcmp(argv[i], "--ir") == 0) {
            dump_ir = 1;
        } else if (strcmp(argv[i], "--ast") == 0) {
            dump_ast = 1;
        } else if (strcmp(argv[i], "--class") == 0) {
            dump_class = 1;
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
    return compile_source_to_class(src, out, out_dir, classpath, dump_ir,
                                   dump_ast, dump_class) == 0
               ? 0
               : 1;
}
