# S2 设计：native 机制 + System/PrintStream 类文件化

> 前置：S1（`package` 声明 + 名称解析 + `java/lang/*` 异常层次进 Bootstrap）已落地。

## 目标

让 `System.out` 不再是 VM 的特判，而是**真的静态字段**：

- `java/lang/System` 是 Bootstrap 里的类文件，`out`/`err` 是 `static final java/io/PrintStream` 字段，由 `<clinit>` 创建。
- `java/io/PrintStream` 是 Bootstrap 里的类文件，打印方法全部 `ACC_NATIVE`（没有 `Code` 属性）。
- csgv 有一张**原生方法注册表**：按 `(owner, name, desc)` 找 C 函数，负责把参数打印出来。
- 删掉 csgv 里 `getstatic java/lang/System.out → 压 null` 和 `invokevirtual println → 直接 printf` 这两处特判。

## 关键决策

1. **`PrintStream` 放 `java/io`，不放 `java/lang`。**
   javac 编译 `System.out.println(x)` 得到的是 `getstatic java/lang/System.out:Ljava/io/PrintStream;` + `invokevirtual java/io/PrintStream.println(...)`。字段描述符和 owner 必须逐字对齐 JDK，否则 javac 产物在 csgv 上解析不到字段/方法。

2. **`native` 用「没有方法体」这条既有通道，但语义独立。**
   csgc 已有 `is_abstract`：不lower方法体、不写 `Code`。`native` 复用它的一半（无 `Code`、`ACC_NATIVE`），但要单独一个 `is_native` 标记，因为：
   - `abstract` 与 `native` 互斥（JLS 8.4.3.1：`native` 方法必须有实现，只是实现不在 class 文件里）；
   - `abstract` 类不可实例化、`abstract` 方法参与接口闭包判定；`native` 两样都不参与；
   - classfile 写 `ACC_NATIVE(0x0100)` 而不是 `ACC_ABSTRACT(0x0400)`。

3. **原生实现放在 `vm.c` 内的一张注册表里，不做 JNI。**
   `Value`/`Vm`/`Frame`/`Obj` 目前都是 `vm.c` 的私有类型（`include/vm.h` 只有一个入口声明）。抽 `vm_internal.h` 是更大的重构，S2 不做；原生方法集中在 `vm.c` 里一段带注释的区域，用
   ```c
   typedef int (*NativeFn)(Vm *vm, Frame *f, const MethodInfo *m, int argc);
   static const NativeEntry natives[] = { { "java/io/PrintStream", "println", "(I)V", native_println_int }, ... };
   ```
   分派：`invoke*` 命中 `ACC_NATIVE` 就调 `native_dispatch()`，它从操作数栈弹接收者与实参（按描述符展槽），把结果压回（原生方法都是 `void`，S2 不需要返回值）。

4. **打印语义逐条照搬现状，零行为变化。**
   现有 154 个用例依赖这些细节：`println(double)` 用 `%.9g`、`println(Object)` 对实例打印**类名**（教学简化）、`println(null)` 打 `null`、`println(char)` 打单字符而不是数字。原生实现必须逐条复用现有分支，不能「顺手改成 Java 语义」。

5. **csgc 的 `System.out.println(x)` 仍是语法糖（`AST_ST_PRINT`）。**
   它产出的字节码本来就是标准形态（`getstatic` + `invokevirtual`），S2 只是把**运行期**的特判换成真类。这符合 README 的硬原则「能降级为已有字节码的糖，优先只改 csgc」。真正的「按类型解析 `out` 字段 → 再在 `PrintStream` 上解析 `println`」需要外部类的静态字段访问 + 外部类实例方法调用，两样都不在 S2 范围（S2 记录为后续切片）。

6. **需要全限定名（FQN）类型引用。**
   `rt/java/**` 里没有 `import`（S1 明确不做），所以 `System.java` 只能写 `java.io.PrintStream`。做法：parser 的 `parse_type` / `new` 接受点分名，`names.c` 把 `a.b.C` 归一成 `a/b/C` 再按 classpath/Bootstrap 探测；已经是 `/` 形式的照旧。

7. **`fd` 字段决定输出流。**
   `PrintStream` 有 `private int fd;`（1=stdout，2=stderr），`System.<clinit>` 里 `out = new PrintStream(1); err = new PrintStream(2);`。这样 `System.err.println` 在 javac 产物上顺带可用，不需要第二套特判。

## 依赖顺序（Bootstrap 编译顺序）

`1. java/io/PrintStream.java` → `2. java/lang/System.java`（`System` 的字段类型引用 `PrintStream`，csgc 用 `-cp $BootDir` 查它）。

## 非目标

- JNI（`System.loadLibrary`、`native` 注册到外部 so/dll）。
- `printf`/`format`、`StringBuilder`、`String.valueOf`、`PrintStream.write`。
- `System.in`、`System.gc`、`System.currentTimeMillis` 等其余 `System` 方法。
- 删除 csgc 的 `println` 语法糖（需要先有外部类静态字段与实例方法调用）。
- `PrintStream` 的 `FilterOutputStream` 父类与 `IOException` 体系。

## 验收

1. `make test` 数字不倒退（154 用例 + 19 smoke）。
2. `csgp -v build/rt/bootstrap/java/io/PrintStream.class` 能看到 `ACC_NATIVE` 且无 `Code` 属性。
3. `csgp -v build/rt/bootstrap/java/lang/System.class` 能看到 `out`/`err` 字段（描述符 `Ljava/io/PrintStream;`）与 `<clinit>`。
4. javac 产物的 `System.out.println` / `System.err.println` 在 csgv 上输出正确（smoke 新用例）。
5. csgc 产物（走语法糖）输出与 S1 完全一致。

## 验收记录（2026-12-15）

| 条 | 证据 | 结果 |
|----|------|------|
| 1 | `make test`：**154 用例全过**；`make smoke`：**23 个全过**（S1 末为 19 个，新增 `NativePrint`×2 轨 + `native` 契约×2 轨） | 通过 |
| 2 | `csgp -v build/rt/bootstrap/java/io/PrintStream.class` → 15 个 `public native void print/println(...)`，`javap -p` 同样列出且无 Code | 通过 |
| 3 | `javap -p -c build/rt/bootstrap/java/lang/System.class` → `out`/`err` 描述符 `Ljava/io/PrintStream;`，`<clinit>` 里 `new PrintStream(1)`/`(2)` + `putstatic` | 通过 |
| 4 | smoke `javac/NativePrint`：`System.out`/`err` 各重载、`print` 不换行、`println()`、`println(null)` 全中，stdout 与 `.out` 一致、stderr 与 `.err` 一致 | 通过 |
| 5 | smoke `java/NativePrint`：csgc 同一份源码 → `java -Xverify:all` 输出与 javac 轨逐字一致；另比对 `csgp -c` 指令集合（aload_0/bipush/getstatic/invokespecial/invokevirtual/ldc/return）与常量池里 `java/io/PrintStream` 相关 Utf8 完全同构 | 通过 |

附带确认的行为：`java/Nat`（用户类声明 `native void ping()` 后调用）→ `csgv: unsupported native method Nat.ping()V`，退出码 1，不是静默空实现。