#ifndef LOWER_H
#define LOWER_H

#include "ast.h"
#include "ir.h"

/* 把单个类的语法 AST 降为 IR：名字解析、slot、for 降糖、描述符。
   prog 提供源文件名（用于报错），ast 是被降糖的那个类。失败返回 -1。 */
int lower_program(const AstProgram *prog, const AstClass *ast, IrProgram *out);

/* 共享类型表（模块批编译）：整个编译构建一次，各 IrProgram 借用，
   避免过去「每类一份全量 type_decls 深拷贝」的 O(n²) 复制。
   - lower_build_type_table：按合并后程序构建（调用方拥有，配套 *_free）。
   - lower_set_shared_type_table：装上后 lower_program 借用同一份；
     传 (NULL, 0) 撤销，恢复每程序自建。 */
IrTypeDecl *lower_build_type_table(const AstProgram *prog, int *out_count);
void lower_set_shared_type_table(IrTypeDecl *table, int count);
void lower_type_table_free(IrTypeDecl *table, int count);

#endif
