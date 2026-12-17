#include "compiler.h"
#include "classfile.h"
#include <stdio.h>
#include <string.h>

static void usage(const char *prog) {
    fprintf(stderr,
            "usage: %s [-cp classpath] <source.java> [-o output.class] [-d outdir] [--ir] [--ast] [--class] [options]\n"
            "       %s --module <srcroot> -d <outdir> [-cp classpath] [--parse-only] [--parameters]\n"
            "  -cp           类路径（目录 / jar / zip / jmod，Windows 用 ';'，Unix 用 ':'），默认 \".\"\n"
            "  -o            主类输出文件；一个文件里有多个类时，其余类写到同目录的 <类名>.class\n"
            "  -d            输出目录：所有类都写成 <目录>/<包路径>/<类名>.class（与 javac -d 一致）\n"
            "  --module      模块批编译：递归收集 <srcroot> 下全部 .java，共享模块符号表\n"
            "  --parse-only  只做词法+语法检查，不跑 sema/codegen（可配合 --module 做全量扫描）\n"
            "  --parameters  为方法和构造器写出 MethodParameters（参数名）属性\n"
            "  --platform    平台类库：jdk17（CSG_JDK17/JAVA_HOME 的 jmods）、目录路径，或 rt（默认教学 rt）\n"
            "  --ir          同时导出 IR 树的 JSON（与 .class 同名，后缀改为 .ir.json）\n"
            "  --ast         同时导出 AST 树的 JSON（与 .class 同名，后缀改为 .ast.json）\n"
            "  --class       同时导出 ClassFile 的 JSON（与 .class 同名，后缀改为 .class.json）\n",
            prog, prog);
}

int main(int argc, char **argv) {
    const char *src = NULL;
    const char *out = NULL;
    const char *out_dir = NULL;
    const char *classpath = ".";
    const char *module_root = NULL;
    const char *platform = NULL;
    int dump_ir = 0;
    int dump_ast = 0;
    int dump_class = 0;
    int parse_only = 0;
    int parameters = 0;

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
        } else if (strcmp(argv[i], "--module") == 0) {
            if (i + 1 >= argc) {
                usage(argv[0]);
                return 1;
            }
            module_root = argv[++i];
        } else if (strcmp(argv[i], "--platform") == 0) {
            if (i + 1 >= argc) {
                usage(argv[0]);
                return 1;
            }
            platform = argv[++i];
        } else if (strcmp(argv[i], "--ir") == 0) {
            dump_ir = 1;
        } else if (strcmp(argv[i], "--ast") == 0) {
            dump_ast = 1;
        } else if (strcmp(argv[i], "--class") == 0) {
            dump_class = 1;
        } else if (strcmp(argv[i], "--parse-only") == 0) {
            parse_only = 1;
        } else if (strcmp(argv[i], "--parameters") == 0) {
            parameters = 1;
        } else if (!src) {
            src = argv[i];
        } else {
            usage(argv[0]);
            return 1;
        }
    }

    if (platform && compiler_set_platform(platform) != 0) return 1;
    if (!module_root && !src) {
        usage(argv[0]);
        return 1;
    }
    if (module_root) {
        cf_set_emit_parameters(parameters);
        return compile_module(module_root, out_dir, classpath, parse_only,
                              parameters) == 0 ? 0 : 1;
    }
    if (parse_only) {
        if (dump_ast)
            return compile_source_parse_only_ast_json(src, out) == 0 ? 0 : 1;
        return compile_source_parse_only(src) == 0 ? 0 : 1;
    }
    cf_set_emit_parameters(parameters);
    return compile_source_to_class(src, out, out_dir, classpath, dump_ir,
                                   dump_ast, dump_class) == 0
               ? 0
               : 1;
}