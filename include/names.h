#ifndef NAMES_H
#define NAMES_H

#include "ast.h"

/* 按 JLS 6.5.5（教学子集）把编译单元里的简单类名解析成二进制名，
   并在 sema 之前一次性改写 AST。解析顺序：本单元声明 → 单类型 import
   → 同包 → 按需 import（含隐式 java.lang）→ 默认包；都不命中则保留原名，
   交给 sema 报未知类型。import 声明的语法与合法性（找不到类/包、重复冲突、
   与单元声明冲突）也在这一趟校验，诊断带 import 的源码位置。

   解析失败（非法 import、名字歧义、内存不足）返回 -1，AST 可能已被部分改写。 */
int resolve_unit_names(AstProgram *program, const char *classpath);

/* 模块批编译的头部预解析：只解析 outer_name / super_name / ifaces 等继承
   关系并给类名加包名，使后续完整解析能沿模块内其它源文件的继承链查找
   继承的嵌套成员类型。 */
int resolve_unit_names_headers(AstProgram *program, const char *classpath);

/* 模块批编译的共享源符号索引：解析 import/同包/按需导入时，除 classpath 外
   也把这些同模块声明的二进制类名当作可见类型；模块声明表让继承链遍历可以
   进入其他源文件的类。names 仅借用数组与字符串。

   模块类名同时会被登记进全局 Symtab（sym.h）：module_has_class /
   module_has_package / find_local_class_decl 走 O(1) 查找，
   语义与原线性扫描逐分支等价（见 names.c 内注释）。 */
void names_set_module_classes(char **binary_names, int count);
void names_set_module_decls(AstClass **classes, int count);
void names_clear_module_classes(void);

/* 头部预解析（resolve_unit_names_headers）把每个编译单元的类名改写成
   二进制名之后调用：此后模块类名全部稳定为二进制名，
   find_local_class_decl 启用 O(1) 快路径。 */
void names_set_module_binary_phase(void);

#endif