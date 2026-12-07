#ifndef COMPILER_H
#define COMPILER_H

/* dump_ir 非 0 时，在生成 .class 的同时把 IR 树导出为同名 .json */
int compile_source_to_class(const char *src_path, const char *out_path, int dump_ir);

#endif
