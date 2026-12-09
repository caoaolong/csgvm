#ifndef COMPILER_H
#define COMPILER_H

/* classpath 供他类方法签名解析（NULL 视为 "."）。
   out_path 指定主类输出文件（NULL 时按类名写到当前目录）；
   out_dir 非 NULL 时所有类都写到该目录，文件名为 <类名>.class。
   一个源文件可声明多个顶层类，每个类产出一个 class 文件。
   dump_ir / dump_ast / dump_class 非 0 时分别导出
   .ir.json / .ast.json / .class.json。 */
int compile_source_to_class(const char *src_path, const char *out_path,
                            const char *out_dir, const char *classpath,
                            int dump_ir, int dump_ast, int dump_class);

#endif
