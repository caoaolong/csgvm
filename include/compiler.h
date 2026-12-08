#ifndef COMPILER_H
#define COMPILER_H

/* classpath 供他类方法签名解析（NULL 视为 "."）。
   dump_ir / dump_ast / dump_class 非 0 时分别导出
   .ir.json / .ast.json / .class.json。 */
int compile_source_to_class(const char *src_path, const char *out_path,
                            const char *classpath, int dump_ir, int dump_ast,
                            int dump_class);

#endif
