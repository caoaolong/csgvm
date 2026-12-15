# S1 设计：包声明 + java.lang 异常层次进 Bootstrap

**目标：** 让 `java.lang.*` 异常类成为真正的引导类（Bootstrap 定义、二进制名 `java/lang/X`），
使 javac 产物里的 `try/catch` 能在 csgv 上正确捕获。

## 为什么需要先做「包声明」

勘察发现 csgc **完全没有 package 概念**：`sema.c` 的 `same_package()` 恒为真，
`include/ast.h` 注释写着「本工程没有 package 声明」。而 rt 的异常层次是默认包里的
`Throwable` / `Exception` / `ArithmeticException`。

javac 的异常表 `catch_type` 写的是 `java/lang/ArithmeticException`；csgv 的
`value_instanceof()` 对 `java/*` 名一律走硬编码分支（只有 `Object` / `String` 特判），
loader 的引导白名单也只有 `java/lang/Object`。结果：**任何 javac 编译出的 try/catch
在 csgv 上都匹配不到 catch 子句，异常直接以未捕获终止**（已实测）。

所以 S1 的前置是「包声明 + 名称解析」，这不是可选项，而是 javac 语义的基础层
（JLS 6.5.5 / 7.5.1）。

## 名称解析规则（本里程碑实现范围）

对编译单元内出现的每个**简单类名**，按以下顺序解析为二进制名：

1. 本编译单元声明的同名类 → `<pkg>/Name`（同包优先，JLS 6.5.5.1）；
2. 同包：`<classpath>/<pkg>/Name.class` 存在 → `<pkg>/Name`；
3. 隐式 `java.lang`：`<bootstrap>/java/lang/Name.class` 存在（或内建 `Object`）→ `java/lang/Name`；
4. 默认包：`<classpath>/Name.class` 存在 → `Name`（兼容既有用例与先编译的兄弟类）；
5. 都不命中 → 保持原名，交给 sema 报「未知类型」。

明确不做（留给后续里程碑）：`import` 声明、跨包同名类、嵌套类、`java.*` 之外的标准库包。

解析在 **sema 之前一次性改写 AST**：此后 sema / lower / classfile / stackmap 全部
在「二进制名」这一个名字空间里工作，不再有 `Object` 与 `java/lang/Object` 两套写法并存。

## 引导类加载

- `rt/java/lang/*.java` 带 `package java.lang;`，编译产物落在 `build/rt/bootstrap/java/lang/`。
- loader 白名单从「仅 `java/lang/Object`」改为「**bootstrap 根目录里存在该 class 文件**即允许」；
  `java/lang/Object` 仍由 VM 合成（无源文件）。
- 双亲委派不变：`java/*` 只能由 Bootstrap 定义，App 不得从 `-cp` 加载。

## 异常对象

- `Throwable` 增加 `String msg` + `getMessage()`；各子类补 `(String)` 构造器转发 `super(msg)`。
- csgv 内建异常（NPE / AIOOBE / ArithmeticException / ClassCastException / ArrayStoreException）
  改用 `java/lang/X` 分配，与 HotSpot 的「预分配无消息异常」语义一致。
- `AssertionError` 仍挂 `RuntimeException`（既有教学简化，保留并在 README 标注）。

## 验收

- `make test` 153 个回归用例全绿（异常类名从 `Exception` 变为 `java/lang/Exception`，用例源码无需改动）。
- 新增 smoke：javac 编译的 `try/catch` 程序在 csgv 上输出与 `java` 一致。
- 新增回归：`package` 声明单元的编译与运行。