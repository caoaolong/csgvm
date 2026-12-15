# S3 设计：`String` 真实对象化（第一阶段最小竖切）

> 前置：S1（`package`、名称解析、`java/lang/*` 异常层次）与 S2（native 机制、`System`/`PrintStream` 类文件化）已完成；T8 已补字段与局部 `final` 语义。
>
> 本阶段决策：内部表示采用 **JDK 8 风格 `char[] value`**；首个里程碑只做**最小竖切**，先让字符串成为 `java/lang/String` 实例并打通 `length` / `equals` / `hashCode`，不一次性铺开全部字符串 API。

## 1. 现状证据

当前 csgv 的字符串不是普通 Java 对象，而是 `vm.c` 内建堆类型：

- `ObjKind.OBJ_STRING` 用 `const char *text` 保存 UTF-8 文本，另有 `cp_index` 用于常量池去重；它不是 `OBJ_INSTANCE`，没有 `inst_class` / `slots`。
- `ldc` 与 String 类型 `ConstantValue` 走 `intern_string()`：按 `text` 线性扫描堆去重，返回 `OBJ_STRING` 句柄。
- 字符串拼接走 `invokedynamic` 的 `makeConcatWithConstants` / `makeConcat` 内建链接，最终 `heap_new_string()` 分配的仍是 `OBJ_STRING`。
- `PrintStream` 排版、`append_value()`、`value_as_string()`、`checkcast/instanceof`、`String[]` 元素存取和数组打印都直接特判 `OBJ_STRING`。
- `rt/java/lang/` 下没有 `String.java`。因此 `s.length()`、`s.equals(...)`、`s.hashCode()` 无法按普通虚方法解析；`invokevirtual` 的 `instance_of()` 还会明确拒绝非 `OBJ_INSTANCE`。
- VM 已有 `OBJ_CHAR_ARRAY` 与 `C` 数组存取；S3a 时标量 `char` 的完整源码/描述符链尚未补齐。S3b 第一刀已补齐标量 `C`、字符字面量、`PrintStream.println(char)` 与 `String.charAt()`；`char[]` 读取表达式仍沿用窄整数简化类型。

## 2. 目标

1. `java/lang/String` 成为 Bootstrap 中的真实类文件：
   - `private final char[] value;`
   - `public native int length();`
   - `public native boolean equals(Object other);`
   - `public native int hashCode();`
2. csgv 中每个字符串运行时对象同时具备：
   - `OBJ_INSTANCE` 形态：`inst_class = java/lang/String`，字段槽按真实类布局初始化；
   - 一个真实的 `value` 字段，指向 `OBJ_CHAR_ARRAY`；
   - VM 私有的 UTF-8 文本缓存，供打印、拼接 recipe、异常消息等既有 C 路径使用。该缓存是运行时实现细节，不是 Java 字段，也不改变 Java 可见语义。
3. `ldc`、String `ConstantValue`、拼接结果统一通过 String 分配助手创建，不再产生“没有类的” `OBJ_STRING` 实例。
4. `length/equals/hashCode` 走 S2 已建立的 `ACC_NATIVE` → `NATIVES[]` 注册表，而不是在 `invokevirtual` 中按方法名写死特判。
5. 既有字符串输出、`String[]`、数组协变、`instanceof/checkcast`、异常与 smoke 行为不回归。

## 3. 关键设计

### 3.1 类文件：`rt/java/lang/String.java`

新增源码，形态对齐 JDK 8 的最小子集：

```java
package java.lang;

public final class String {
    private final char[] value;

    public native int length();
    public native boolean equals(Object other);
    public native int hashCode();
}
```

说明：

- `value` 是 `[C` 字段；`final` 由 T8 编译为字段 `ACC_FINAL`。
- 三个方法均无方法体、有 `ACC_NATIVE`，与 `PrintStream` 的编译形态一致。
- 类上的 `final` 修饰符当前只会被 parser 接受；T8 明确未写类级 `ACC_FINAL`。这不影响本阶段方法分派，也不影响 csgv 自己的类层次检查；不在本阶段顺手扩大到类 final 实现。
- 不声明构造器。`ldc` 与拼接由 VM 直接分配并填充字段，类比 JVM 对字符串常量的特殊创建路径；用户显式 `new String(...)` 属于后续阶段。

Bootstrap 编译顺序中，`String.java` 应放在异常层次之后、`PrintStream.java` / `System.java` 之前。虽然字段和方法描述符只是常量池符号，但显式提前可避免后续在 native 方法签名解析或编译器类读取时产生顺序依赖。`tests/test.ps1` 与 `tests/smoke.ps1` 的显式 `$rtFirst` 列表都要同步。

### 3.2 运行时对象布局

继续复用 `Obj` 已有字段，不新增对象类型：

- `kind = OBJ_INSTANCE`；
- `inst_class =` 已加载并完成 Prepare/Initialize 的 `java/lang/String`；
- `slots` 由 `init_instance_slots()` 按 `String` 及其父类布局分配；
- `value` 槽写入一个 `OBJ_CHAR_ARRAY` 句柄；
- `text` / `text_owned` 继续保存 UTF-8 缓存。

`OBJ_STRING` 枚举可在迁移期保留，避免与 `OBJ_STRING_ARRAY` 等数组类型产生大面积编号/命名混淆，但新分配路径不再使用它。所有“判断一个引用是不是字符串”的地方统一改为助手，而不是继续散落 `kind == OBJ_STRING`：

```c
static int obj_is_string(Vm *vm, const Obj *o);
static const char *string_utf8(Vm *vm, Obj *o);
```

`obj_is_string()` 以 `inst_class` 的二进制名 `java/lang/String` 为准；迁移期可兼容旧 `OBJ_STRING`，但所有分配点切换后不应再有旧对象。

### 3.3 UTF-8 与 `char[]` 的关系

新增内部转换：

```c
static int utf8_to_utf16(const uint8_t *bytes, size_t len,
                         int32_t **out_units, int32_t *out_count);
```

- 输入按 class 文件中的 modified UTF-8 / 既有字符串字节处理；常见 ASCII 与 BMP 字符直接解码为 UTF-16 code unit。
- 增补字符按 UTF-16 代理对展开，`char[]` 长度是 code unit 数，而不是 Unicode 码点数。
- 非法编码属于 class 文件加载/校验问题；若 loader 尚未完整校验，本阶段至少返回运行时错误，不静默截断。
- 对 `ldc` 常量，`text` 可继续指向存活 `ClassFile` 内的 UTF-8；对拼接结果，`text_owned=1`，与现有 `heap_new_string()` 相同。`value` 数组是独立分配的 VM 数组对象。

字符串不可变，因此创建后不需要维护 `value` 与 UTF-8 缓存的双向同步；native 方法和 VM 内部路径都不能修改 `value`。

### 3.4 常量驻留与拼接

- `ldc` / `ldc_w` / String `ConstantValue` 仍按文本全局去重；命中时返回同一个 `String` 实例句柄。这保持 `"a" == "a"` 的教学语义。
- 去重键仍是 UTF-8 文本，而不是某个类的常量池下标；跨类相同字面量必须是同一驻留对象。
- `makeConcatWithConstants` / `makeConcat` 完成 recipe 拼接后，调用统一的 `string_alloc_owned()`，返回普通 `String` 实例。拼接结果**不**自动驻留，符合 JLS 对新拼接字符串的身份语义。
- 本阶段不实现显式 `String.intern()`；但内部驻留表可在后续替换为哈希表，当前线性扫描与堆容量教学模型一致。

### 3.5 Native 方法返回值

S2 的 native 函数只覆盖 `void` 打印方法；`String` 方法需要返回值。沿用 `NativeFn` 签名，不引入 JNI：

1. native 实现按描述符弹出参数和接收者；
2. 完成计算；
3. 将一个 `Value` 压回当前调用者帧 `f->stack`。

调用点在 `native_invoke()` 返回后直接 `break`，不会再由通用调用机制压返回值，因此 native 函数自身负责完整栈效应。

注册表新增：

```c
{"java/lang/String", "length", "()I", string_native_length},
{"java/lang/String", "equals", "(Ljava/lang/Object;)Z", string_native_equals},
{"java/lang/String", "hashCode", "()I", string_native_hashCode},
```

语义：

- `length()`：返回 `value` 数组长度（UTF-16 code units）。
- `equals(Object)`：
  - 同一对象句柄快速返回 `true`；
  - 参数为 `null` 或不是 `java/lang/String` 实例时返回 `false`；
  - 否则逐 code unit 比较两个 `value`。
- `hashCode()`：按 JDK 公式计算，并使用无符号中间运算避免 C 有符号溢出未定义行为，最后转为 `int32_t`：
  \[
  h = 31h + c
  \]

接收者为 `null` 时，由 invoke 指令的空指针路径在进入 native 前抛出 `NullPointerException`。S3a 首次提交时该路径仍是 VM 致命错误；随后的 invoke NPE 小补丁已将 `invokevirtual`/`invokespecial`/`invokeinterface` 统一接入 Java 异常分发。

### 3.6 编译器侧

预期不需要新增字符串语法或 IR：

- `s.length()` / `s.equals(s2)` / `s.hashCode()` 走既有实例方法解析、lower 与 `invokevirtual` codegen。
- csgc 编译用户用例时从 `-cp` 指向的 Bootstrap 读取 `java/lang/String.class`，获得方法描述符。
- 字符串字面量仍发 `ldc`，拼接仍发 `invokedynamic`；本阶段不改变 csgc 的字符串糖。

首个实现任务应先写一个最小 Java 用例验证“csgc 能编译 `String.java` 且用户类能解析这些 native 方法”。如果 csgc 对 `java.lang` 同名内建类型存在硬编码而不读类文件，再做最小名称解析修正；不预先重构整个类型系统。

## 4. 需要同步修改的 VM 路径

实现时以 `OBJ_STRING` 全量搜索为准，至少覆盖：

1. `value_as_string()`：从 `String` 实例的缓存文本取值。
2. `native_put_value()` 的引用排版分支与 `PrintStream`：打印 `String` 内容。
3. `append_value()`：拼接参数中的字符串。
4. `value_instanceof()` / `checkcast`：删除字符串特殊分支或改为基于真实类的通用路径。
5. `OBJ_STRING_ARRAY` 元素存取、`aastore` 类型检查与数组打印：数组元素现在是 `inst_class=java/lang/String` 的 `OBJ_INSTANCE`。
6. 异常消息中对字符串参数的排版。
7. 堆释放：`text_owned`、`value` 数组和 `slots` 仍由现有释放逻辑处理；`value` 是独立堆对象，不随宿主对象递归释放（当前 VM 无 GC/所有权树，堆统一在 VM 销毁时释放）。

## 5. 非目标

本阶段明确不做：

- ~~标量 `char` 源码/字面量/算术链补全，以及 `charAt`~~（S3b 第一刀已完成；`toCharArray` 仍未做）。
- `substring`、`indexOf`、`startsWith`、`replace`、`split`、`trim`、`format`。
- `StringBuilder` / `StringBuffer` 真实类化；`makeConcatWithConstants` 仍由 VM 内建实现生成 `String`。
- `String.valueOf` 全部重载、`String.join`、`getBytes`、构造器族（`new String(...)`）。
- 显式 `intern()`、字符串常量池跨类共享的新哈希表。
- 反射、JNI、`System.arraycopy` 语义完善。
- JDK 9+ 的 `byte[] value + coder` 紧凑字符串模型。

## 6. 测试与验收

基线为 **160 个 tests/cases + 23 个 smoke，0 失败**。S3 第一阶段完成后只能增加或修正用例，不能让既有数字倒退。

计划新增：

1. `tests/cases/string_methods.java` + `.out`：
   - 字面量与拼接结果的 `length()`；
   - `equals()` 的相同内容、不同内容、`null`、非 String 参数；
   - `hashCode()` 对 ASCII 字符串的确定值；
   - 同类字面量 `==` 驻留身份。
2. 已增加 `npe_invoke.runerr` 与 `npe_invoke_catch.out`：未捕获时错误为 `java/lang/NullPointerException`，捕获用例覆盖 `invokevirtual` 与 `invokeinterface`；另加双轨 smoke `InvokeNpe`。
3. `tests/smoke/StringMethods.java`（及期望输出）：
   - javac → csgv 轨：验证 javac 生成的 `length/equals/hashCode` 分派；
   - csgc → `java -Xverify:all` 轨：验证 csgc 生成的标准字节码可被真实 JVM 校验运行。
4. 既有 `strings`、`array_strings`、`array2_string`、`NativePrint`、异常与 lambda 字符串捕获用例全部通过。
5. `csgp -v build/rt/bootstrap/java/lang/String.class` 能看到：
   - `private final [C value`；
   - 三个 `public native` 方法且无 `Code`。
6. `javap -p` 对同一 class 的形态检查作为辅助证据。

## 7. 主要风险

- **Bootstrap 编译顺序/编译器硬编码**：csgc 可能把 `String` 当内建描述符而不读 `String.class`，或编译 `String.java` 时对无构造器/native 方法有隐含假设。先用最小编译任务验证。
- **对象类型假设分散**：大量代码把 `OBJ_STRING` 与 `OBJ_INSTANCE` 分开处理；只改 `ldc` 会在数组、打印或 `checkcast` 处产生运行时类型错误。需要统一谓词并靠全量回归兜底。
- **UTF-8/UTF-16 长度差异**：`length()` 不能继续直接使用 `strlen(text)`；必须以解码后的 `char[]` 长度为准。
- **native 栈效应**：带返回值的 native 方法是首次出现，需确认参数槽、接收者和返回值压栈与 `desc_arg_slots()` 一致。
- **字符串数组命名误导**：`OBJ_STRING_ARRAY` 是“元素为字符串引用的引用数组”，与字符串对象本身的 `OBJ_STRING` 类型不是一回事；迁移时不做无关重命名，避免扩大 diff。

## 8. 验收记录（2026-12-15）

| 条 | 证据 | 结果 |
|----|------|------|
| 回归基线 | 改动前 `make test`：160 cases + 23 smoke，0 失败 | 通过 |
| 最终回归 | `make test`：**161 cases + 25 smoke，0 失败、0 跳过** | 通过 |
| String 类形态 | `javap -p -v build/rt/bootstrap/java/lang/String.class`：`private final char[] value`（`0x0012 ACC_PRIVATE,ACC_FINAL`）；`length/equals/hashCode` 为 `ACC_PUBLIC,ACC_NATIVE`（`0x0101`）且无 `Code` | 通过 |
| csgc/csgv 用例 | 新增 `tests/cases/string_methods.java` + `.out`，覆盖驻留身份、`length`、内容 `equals`、`null`/非 String 参数、`hashCode`、空串 | 通过 |
| javac/csgc 双轨 | 新增 `tests/smoke/StringMethods.java` + `.out`；javac→csgv 与 csgc→`java -Xverify:all` 均通过 | 通过 |
| 既有字符串路径 | `strings`、`array_strings`、`array2_string`、`NativePrint`、`class_literal` 与全量回归通过 | 通过 |

实现中额外补了两个编译器连接点：

1. `names.c` 在 classpath 发现 `String.class` 后会把 `String.class` 归一为 `java/lang/String`；sema 类字面量检查因此增加二进制 FQN 分支（`java/lang/String`、`java/lang/Object` 与任意含 `/` 的已归一名称）。
2. csgc 实例调用原本只在本编译单元 AST 中查方法；String 是 Bootstrap 二进制类，因此在 `AST_EX_CALL` 接收者为 `AST_TY_STRING` 时，通过既有 `resolve_external_method()` 读 `String.class` 描述符并生成 `invokevirtual`。外部方法参数类型仍沿用既有“按个数 + 描述符”的简化检查，未在本阶段重构完整重载决议。

未覆盖：blank final、完整 String API 与构造器均不在 S3a 阶段。标量 `char` 与 `charAt` 已由后续 S3b 第一刀完成；`null.length()` 的 Java `NullPointerException` 异常化已在 S3a 后的独立 invoke NPE 补丁中完成。
