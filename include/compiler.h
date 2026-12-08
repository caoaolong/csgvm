#ifndef COMPILER_H
#define COMPILER_H

/* dump_ir / dump_ast 非 0 时，在生成 .class 成功后分别导出：
   .ir.json（IR）与 .ast.json（AST） */
int compile_source_to_class(const char *src_path, const char *out_path,
                            int dump_ir, int dump_ast);

#endif
