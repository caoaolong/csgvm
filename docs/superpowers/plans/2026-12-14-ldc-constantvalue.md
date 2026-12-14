# L3 ldc + ConstantValue Implementation Plan

> **For agentic workers:** 按任务顺序实现；每步可独立验证。

**Goal:** csgv Prepare 应用 ConstantValue；ldc 支持 Class/MethodType/MethodHandle；csgc 支持 `T.class`。

**Architecture:** classfile 解析 ConstantValue → prepare_statics 写入；堆增 OBJ_CLASS/MT/MH；csgc 类字面量 → CONSTANT_Class + ldc。

**Tech Stack:** C11（csgc/csgv/csgp）、PowerShell 回归、JDK javac/java。

## Global Constraints

- csgc **不写** ConstantValue；已知差异表只改「csgv 读取」侧。
- 不做 MethodHandle.invoke* / 完整反射。
- 不擅自 git commit。
- 保留原有注释；中文回复。

## 文件

| 文件 | 职责 |
|------|------|
| `include/classfile.h` | FieldInfo.constantvalue_index |
| `src/classfile/classfile.c` | 解析字段 ConstantValue |
| `src/vm/vm.c` | prepare 应用；OBJ_*；push_ldc；println |
| `src/classfile/stackmap.c` | ldc tag 7/15/16 → 引用 |
| `include/ast.h` / `ir.h` / parser/sema/lower/codegen | `.class` |
| `src/csgp/csgp.c` | 可选打印 ConstantValue |
| `docs/opcodes.md` / `README.md` | 契约 |
| `tests/cases/*` / `tests/smoke/*` | 用例 |

## Tasks

- [x] T1 ConstantValue 解析 + prepare 应用 + javac→csgv 用例
- [x] T2 ldc Class/MT/MH + println + stackmap
- [x] T3 csgc `T.class` / 基本类型.class + 用例 + HotSpot verify
- [x] T4 文档 + `make test` / `make smoke`
