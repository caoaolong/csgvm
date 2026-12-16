#ifndef COMPILER_H
#define COMPILER_H

int compile_source_to_class(const char *src_path, const char *out_path,
                            const char *out_dir, const char *classpath,
                            int dump_ir, int dump_ast, int dump_class);

#endif
