#ifndef COMPILER_H
#define COMPILER_H

int compile_source_to_class(const char *src_path, const char *out_path,
                            const char *out_dir, const char *classpath,
                            int dump_ir, int dump_ast, int dump_class);

/* 仅语法检查：lex + parse，不跑 sema/codegen。成功 0，失败 -1。 */
int compile_source_parse_only(const char *src_path);

/* 仅语法检查并导出 AST JSON（配合 --parse-only --ast [-o out.json]）。 */
int compile_source_parse_only_ast_json(const char *src_path,
                                       const char *out_path);

/* 模块批编译/批量语法检查：递归 src_root 下全部 .java。
   parse_only!=0 时只做 lex+parse；否则逐文件编译到 out_dir。 */
int compile_module(const char *src_root, const char *out_dir,
                   const char *classpath, int parse_only, int parameters);

/* 平台类库模式：
   --platform jdk17  → 使用 JAVA_HOME 下的 jmods
   --platform jdk17  → 使用项目 rt
   --platform <路径> → 使用指定平台类目录 / jmods 目录
   未设置时沿用既有教学 rt（CSG_BOOTSTRAP 或 build/rt/bootstrap）。 */
int compiler_set_platform(const char *spec);
const char *compiler_platform_root(void);
char *compiler_build_classpath(const char *user_cp);

#endif