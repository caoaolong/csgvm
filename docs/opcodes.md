# csgv 字节码指令参考

本文件是 csgv 指令支持范围的唯一清单，状态以代码为准：

- 执行：[`src/vm/vm.c`](../src/vm/vm.c) 的 `exec_loop`
- 产出：[`src/compiler/codegen.c`](../src/compiler/codegen.c) 与 [`src/classfile/classfile.c`](../src/classfile/classfile.c)

统计：JVMS 定义 **202 条**，本 VM 实现约 **130 条**，其中 csgc 会产出含引用比较、try/catch/finally/throw、位运算、窄/二/三维数组、`long` 教学子集在内的常用子集（`nop` 与「读 javac 产物必需」那批不产出）。
csgv 已经能执行 javac 编译的循环、分支、返回引用、`args.length`、字符串拼接、继承与虚分派、`super` 调用、构造器链、接口与默认方法（`invokeinterface`）、`I.super.m()` 与接口私有方法、以及 `long` 算术/位运算一类程序；剩余差异见「未实现」。

---

## 一、已实现（93 条）

### 常量与栈操作

| Opcode | 助记符 | 说明 |
|--------|--------|------|
| `0x00` | nop | 空操作；csgc 不产出，保留以对齐 JVMS |
| `0x01` | aconst_null | 压入 null；`null` 字面量走 `aconst_null` |
| `0x02` | iconst_m1 | 压入 -1 |
| `0x03`–`0x08` | iconst_0 … iconst_5 | 压入 0…5；布尔字面量走 `0x03`/`0x04` |
| `0x10` | bipush | `int8` 立即数 |
| `0x11` | sipush | `int16` 立即数（大端） |
| `0x09`–`0x0a` | lconst_0 / lconst_1 | 压入 long 0/1 |
| `0x12` | ldc | `u1` 常量池下标；Integer / Float / String / Class / MethodType / MethodHandle |
| `0x13` | ldc_w | 同上，`u2` 常量池下标（javac 在池超过 255 项时使用） |
| `0x0e`–`0x0f` | dconst_0 / dconst_1 | 压入 double 0/1 |
| `0x14` | ldc2_w | `u2` 常量池下标；`CONSTANT_Long` / `CONSTANT_Double` |
| `0x57` | pop | 弹出栈顶一项 |
| `0x58` | pop2 | 连弹两项；类别 2 值占两槽时等价弹出一个 long/double |
| `0x59` | dup | 复制栈顶一项（用于 `new` 后保留引用） |
| `0x5a`–`0x5f` | dup_x1 / dup_x2 / dup2 / dup2_x1 / dup2_x2 / swap | 按槽复制；数组复合赋值用 `dup2` 同时复制数组引用与下标；后缀字段/数组自增用 `dup_x1/dup_x2`（宽值用 `dup2_x1/dup2_x2`）把旧值保留在栈底，StackMap 抽象解释器按物理槽模拟这些指令 |

`long`/`double` 在操作数栈与局部变量表中占两槽：值槽 + `TOP`。`float` 为类别 1（单槽）。StackMapTable 序列化时，一个 `long`/`double` 验证类型只写一个逻辑条目；第二槽 `TOP` 只用于 VM/抽象解释器的物理槽模型，不能作为独立验证类型写出。

### 局部变量

| Opcode | 助记符 | 说明 |
|--------|--------|------|
| `0x15` | iload | `u1` 槽位，压入局部变量 |
| `0x16` | lload | 压入 long（占槽 `n` 与 `n+1`） |
| `0x17` | fload | 压入 float |
| `0x18` | dload | 压入 double（占槽 `n` 与 `n+1`） |
| `0x19` | aload | 同上，引用语义（实现与 iload 完全一致） |
| `0x1a`–`0x1d` | iload_0 … iload_3 | 免操作数快表形式 |
| `0x1e`–`0x21` | lload_0 … lload_3 | long 快表 |
| `0x22`–`0x25` | fload_0 … fload_3 | float 快表 |
| `0x26`–`0x29` | dload_0 … dload_3 | double 快表 |
| `0x2a`–`0x2d` | aload_0 … aload_3 | 同上 |
| `0x36` | istore | `u1` 槽位，弹出并写入 |
| `0x37` | lstore | 弹出 long 写入槽 `n`/`n+1` |
| `0x38` | fstore | 弹出 float 写入 |
| `0x39` | dstore | 弹出 double 写入槽 `n`/`n+1` |
| `0x3a` | astore | 同上，引用语义 |
| `0x3b`–`0x3e` | istore_0 … istore_3 | 快表形式 |
| `0x3f`–`0x42` | lstore_0 … lstore_3 | long 快表 |
| `0x43`–`0x46` | fstore_0 … fstore_3 | float 快表 |
| `0x47`–`0x4a` | dstore_0 … dstore_3 | double 快表 |
| `0x4b`–`0x4e` | astore_0 … astore_3 | 同上 |
| `0x84` | iinc | `u1` 槽位 + `int8` 增量；csgv 可执行 javac 产物中的局部自增；csgc 当前统一生成 load/常量/ALU/转换/store 序列，以便复用字段、数组和 `B/S/C` 截断路径 |

VM 用统一的 `Value`（`int` / `long` / `float` / `double` / `ref` / `null` / `TOP`）表示槽位；`long`/`double` 的第二槽为 `TOP`。

### 数组

| Opcode | 助记符 | 说明 |
|--------|--------|------|
| `0x2e` | iaload | 弹出下标与数组引用；越界、null、非对应数组 kind 均报错 |
| `0x2f` | laload | `long[]`；压入类别 2（值 + TOP） |
| `0x30` | faload | `float[]` |
| `0x31` | daload | `double[]`；压入类别 2（值 + TOP） |
| `0x33` | baload | `byte[]`；有符号扩展为 int |
| `0x34` | caload | `char[]`；零扩展为 int |
| `0x35` | saload | `short[]`；有符号扩展为 int |
| `0x32` | aaload | `String[]` / `Object[]` / 本单元类 `T[]` 等引用数组；元素为空槽时压入 null |
| `0x4f` | iastore | 同上，写入方向 |
| `0x50` | lastore | `long[]` 写入 |
| `0x51` | fastore | `float[]` 写入 |
| `0x52` | dastore | `double[]` 写入 |
| `0x54` | bastore | 截断为 `int8` |
| `0x55` | castore | 截断为 `uint16` |
| `0x56` | sastore | 截断为 `int16` |
| `0x53` | aastore | 引用数组写入；按组件类型做子类型检查（协变数组写入失败抛 `ArrayStoreException`） |
| `0xbc` | newarray | `atype`：5=char、6=float、7=double、8=byte、9=short、10=int、11=long；负长度报错 |
| `0xbd` | anewarray | `[Ljava/lang/String;`、`[Ljava/lang/Object;`、本单元 `[L…;` |
| `0xc5` | multianewarray | 矩形 `new T[m][n]` / `new T[m][n][p]`（`dimensions=2/3`）；锯齿 `new T[m][]` / `new T[m][][]` / `new T[m][n][]`（`dimensions` 少于数组 rank，未给出的维为 null）；常量池为 `[[I` / `[[[I` / `[[L…;` 等 |
| `0xbe` | arraylength | null 或非数组报错，不再压回数组引用 |
| `0xc0` | checkcast | 引用向下转型；`null` 通过；失败抛 `ClassCastException`；目标含类、`Object`/`String`、数组二进制名（含引用数组协变） |
| `0xc1` | instanceof | 弹出引用、压入 int；`null` 为 0；目标含类、`Object`/`String`、数组（引用数组按组件子类型；任意数组也是 `Object`） |

数组对象落在 VM 堆表（一维基本类型数组 + 引用数组带组件类型名 + 二/三维外层）；栈上窄整数元素一律按 int。支持 `Object[]` / 本单元 `T[]`/`T[][]`/`T[][][]` / `String[]`，以及 `String[]`→`Object[]` 等协变赋值；四维未做；任意 JDK 类数组仅限本单元类 + `Object`/`String`。

### 整数运算

| Opcode | 助记符 | 说明 |
|--------|--------|------|
| `0x60` | iadd | |
| `0x64` | isub | |
| `0x68` | imul | |
| `0x6c` | idiv | 除零抛 `ArithmeticException`；`INT32_MIN / -1` 按 JVM 规则返回 `INT32_MIN` |
| `0x70` | irem | 除零同上；`INT32_MIN % -1` 返回 0 |
| `0x74` | ineg | 按无符号取负，避免 `INT32_MIN` 的 UB |

### long 运算与转换

| Opcode | 助记符 | 说明 |
|--------|--------|------|
| `0x61` / `0x65` / `0x69` / `0x6d` / `0x71` | ladd / lsub / lmul / ldiv / lrem | 除零抛 `ArithmeticException`；`LONG_MIN / -1` 按 JVM 规则 |
| `0x75` | lneg | 无符号取负 |
| `0x79` / `0x7b` / `0x7d` | lshl / lshr / lushr | 移位量取低 6 位 |
| `0x7f` / `0x81` / `0x83` | land / lor / lxor | |
| `0x85` / `0x88` | i2l / l2i | `(long)int` / `(int)long` |
| `0x94` | lcmp | 压入 -1/0/1，再接 `if*` |
| `0xad` | lreturn | 返回 long |

源语言：`long` 局部/参数/返回/字段与一维/二维 `long[]`/`long[][]`；字面量须带 `L`/`l`；与 `int` 混合运算时自动提升为 `long`，把 `long` 结果写入 `int` 仍需显式窄化 cast；可参与 String `+` 拼接。

### float 教学子集

| Opcode | 助记符 | 说明 |
|--------|--------|------|
| `0x0b`–`0x0d` | fconst_0/1/2 | |
| `0x12`/`0x13` | ldc / ldc_w | `CONSTANT_Float` |
| `0x38` / `0x43`–`0x46` | fstore / fstore_n | |
| `0x62`/`0x66`/`0x6a`/`0x6e`/`0x72` | fadd/fsub/fmul/fdiv/frem | `/0` → ±Inf；`frem`≈`fmodf` |
| `0x76` | fneg | |
| `0x86`/`0x8b`/`0x89`/`0x8c` | i2f/f2i/l2f/f2l | 向零截断 |
| `0x95`/`0x96` | fcmpl/fcmpg | NaN → -1 / +1；再接 `if*` |
| `0xae` | freturn | |
| println | `(F)V` | |

源语言：`float` 局部/参数/返回/字段与一维/二维 `float[]`/`float[][]`；字面量须带 `f`/`F`；混合运算按 `double > float > long > int` 自动提升，窄化到整数需显式 cast；可参与 String `+` 拼接。

### double 教学子集

| Opcode | 助记符 | 说明 |
|--------|--------|------|
| `0x0e`–`0x0f` | dconst_0/1 | |
| `0x14` | ldc2_w | `CONSTANT_Double` |
| `0x18` / `0x26`–`0x29` | dload / dload_n | |
| `0x39` / `0x47`–`0x4a` | dstore / dstore_n | |
| `0x63`/`0x67`/`0x6b`/`0x6f`/`0x73` | dadd/dsub/dmul/ddiv/drem | `/0` → ±Inf；`drem`≈`fmod` |
| `0x77` | dneg | |
| `0x87`/`0x8a`/`0x8d`/`0x8e`/`0x8f`/`0x90` | i2d/l2d/f2d/d2i/d2l/d2f | 向零截断 |
| `0x97`/`0x98` | dcmpl/dcmpg | NaN → -1 / +1；再接 `if*` |
| `0xaf` | dreturn | |
| println | `(D)V` | |

源语言：`double` 局部/参数/返回/字段与一维/二维 `double[]`/`double[][]`；裸小数与 `d`/`D` 后缀为 double；混合运算按 `double > float > long > int` 自动提升，窄化到整数需显式 cast；可参与 String `+` 拼接。

### 数值提升、窄化与 `byte/short/char`

| Opcode | 助记符 | 说明 |
|--------|--------|------|
| `0x85`–`0x87` | i2l / i2f / i2d | int 宽化为 long/float/double |
| `0x88`–`0x8a` | l2i / l2f / l2d | long 转换；到 int 为窄化，到浮点为宽化 |
| `0x8b`–`0x8d` | f2i / f2l / f2d | 浮点到整数向零截断；f2d 为宽化 |
| `0x8e`–`0x90` | d2i / d2l / d2f | 浮点窄化/转换；d2f 可能损失精度 |
| `0x91`–`0x93` | i2b / i2c / i2s | int 截断为有符号 byte、无符号 char、有符号 short |

`byte`/`short`/`char` 在 JVM 操作数栈和局部变量表中都是 int 类别（描述符分别为 `B`/`S`/`C`），字段、方法签名、数组类名和 `newarray` 仍保留精确类型。二元算术和数值比较按数值提升合成 `i2l/i2f/...`；字符串拼接描述符也接受 `B/S/C`，其中 `B/S` 按整数排版，`C` 输出字符。

赋值上下文按 javac/JLS 5.2 的教学子集处理：`int` 常量表达式只有落在目标 `byte`/`short`/`char` 范围内时才允许隐式窄化；非常量或超范围值必须显式 `(byte)`/`(short)`/`(char)` cast，cast 运行时按 JVM 指令截断。当前常量折叠覆盖整数字面量、`char` 字面量、窄化 cast、一元负/按位取反和常见 int 算术/位/移位表达式；暂不折叠 `final` 常量名，也不处理 `long/float/double` 常量窄化。

复合赋值 `+=`、`-=`、`*=`、`/=`、`%=`、`&=`、`|=`、`^=`、`<<=`、`>>=`、`>>>=` 先按二元数值提升或移位提升计算，再由编译器自动补回目标类型转换。局部变量、静态字段、实例字段和数组元素均生成“读旧值 → 提升 → 计算 → 结果转换 → 写回”序列；数组路径用 `dup2` 保留数组引用和下标，再使用对应的 `xaload`/`xastore`。因此 `byte s; s += 1;` 不需要源码显式 cast，而普通 `s = s + 1;` 仍需按赋值规则处理。

三元表达式 `cond ? a : b` 先对条件求布尔值并发出 `ifeq` 跳转：真分支结束后用 `goto` 跳过假分支，两个分支在同一 PC 合并并留下相同槽宽的结果。数值分支同类型时保留该类型，否则按 `double > float > long > int` 提升并合成宽化转换；布尔分支要求两侧均为 `boolean`；引用分支支持子类型/`null` 合并，无公共子类型时退到 `java/lang/Object`。只有整个条件表达式可由字面量条件和常量分支折叠时，才允许作为编译期 `int` 常量走赋值窄化；运行期条件即使分支都是小字面量也不隐式窄化。当前未实现完整 JLS poly 条件表达式、装箱/拆箱混合和引用 lub 推断。

| `0x78` | ishl | 左移；移位量取低 5 位 |
| `0x7a` | ishr | 算术右移；移位量取低 5 位 |
| `0x7c` | iushr | 逻辑右移；移位量取低 5 位 |
| `0x7e` | iand | |
| `0x80` | ior | |
| `0x82` | ixor | `~x` 编成 `x` + `iconst_m1` + `ixor` |

已覆盖负数字面量的两种路径：`iconst_m1` 与 `bipush`/`sipush` 的符号扩展。csgc 支持 `&` `|` `^` `<<` `>>` `>>>` `~`（仅 int）。

### 分支与跳转

| Opcode | 助记符 | 说明 |
|--------|--------|------|
| `0x99` | ifeq | 弹出栈顶与 0 比较 |
| `0x9a` | ifne | 同上 |
| `0x9b`–`0x9e` | iflt / ifge / ifgt / ifle | 弹出栈顶与 0 比较；javac 判 `x < 0` 走这里 |
| `0x9f`–`0xa4` | if_icmpeq / ne / lt / ge / gt / le | 弹出两个 int 比较 |
| `0xa5`、`0xa6` | if_acmpeq / if_acmpne | 弹出两个引用比较（同引用或皆 null） |
| `0xc6`、`0xc7` | ifnull / ifnonnull | 弹出一个引用；`== null` / `!= null` |
| `0xa7` | goto | `int16` 偏移；无 `goto_w` |
| `0xaa` | tableswitch | `int` 选择子；操作数 4 字节对齐；`(hi-lo+1)` 个 `s4` 偏移相对 **tableswitch 操作码** |
| `0xab` | lookupswitch | 同上；`npairs` 个 `(match, offset)`，`match` 升序 |

偏移按 `当前指令起始 pc + offset` 计算，目标必须落在 `[0, code_len)` 内。数值比较走 `if_icmp*`；引用 `==`/`!=` 走 `if_acmp*`；一端为 `null` 字面量时走 `ifnull`/`ifnonnull`。`iflt` 等四条主要服务读 javac 产物。csgc 对 `switch`：选择子为 `int`/`boolean`（按 int），case 为整型常量；`(hi-lo+1) <= case数*2` 时用 `tableswitch`，否则 `lookupswitch`；`break` 编成 `goto` 到 switch 出口。

### 返回

| Opcode | 助记符 | 说明 |
|--------|--------|------|
| `0xac` | ireturn | 弹出返回值交给调用者；入口帧无调用者时打印 `Result: <v>` 并结束 |
| `0xb0` | areturn | 返回引用；入口帧无调用者时打印 `Result: <reference>` |
| `0xb1` | return | 入口帧直接结束进程 |

返回引用（String / 数组 / 对象）已支持，javac 编译的 `static String f() { return "hi"; }` 可直接执行。

### 异常与监视器

| Opcode | 助记符 | 说明 |
|--------|--------|------|
| `0xbf` | athrow | 弹出栈顶引用并栈展开；按 `exception_table` 匹配 handler，未捕获则向 stderr 打印异常类名并以非 0 退出 |
| `0xc2` | monitorenter | 弹出引用；null 抛 `NullPointerException`；单线程可重入（每对象持有计数 +1） |
| `0xc3` | monitorexit | 弹出引用；未持有则报错；持有计数 -1。`synchronized` 语句块经 try/finally 保证异常路径也会 exit |

csgc 支持 `try` / `catch`（含 multi-catch 同 handler 多异常表项）/ `finally` / `throw` / try-with-resources（含声明资源与 Java 9 资源变量复用）以及 `throws` 受检异常检查；`finally` 用复制块实现，无 `jsr`/`ret`；带 `finally` 时禁止 `return`/`break`/`continue` 穿过——**永久简化**，见 README。TWR 关闭资源先于用户 catch/finally 执行，无用户 finally 时支持 return/break/continue 穿过并关闭资源；关闭异常抑制（`addSuppressed`）暂不实现。`throws` 与外部 classfile `Exceptions` 属性参与编译期受检异常传播检查，并写回 `Exceptions` 属性。`Code` 属性写出真实 `exception_table`（未捕获路径用 `catch_type=0`）；除零、null 字段/数组、越界、`checkcast`/`aastore` 失败等内建错误会构造 **Bootstrap 里的 `java/lang/*` 异常类**（Java 源码见 `rt/java/lang/`）并走同一抛送路径。抛送落点只看 `exception_table`：命中 `catch_type` 的 handler 时把操作数栈清成「只压异常对象」再跳到 `handler_pc`（`sp=0` 后压 1 槽），因此 handler 的第一条指令总能按 StackMapTable 的期望看到 `sp=1`；`catch_type=0` 是 catch-all。`value_instanceof` 对 `java/lang/*` 不再有硬编码分支，异常类型匹配完全走常量池点名的类与其 `super` 链。

方法修饰符 `synchronized` 写 `ACC_SYNCHRONIZED`；VM 在进帧时对 `this`（实例）或 `LoadedClass`（静态）加持有计数，退帧（含异常展开）时释放。无多线程、无 `wait`/`notify`。

### 字段与对象

| Opcode | 助记符 | 说明 |
|--------|--------|------|
| `0xb2` | getstatic | 普通静态字段读取：先 `ensure_initialized`（触发声明类的 `<clinit>`）再按槽位读。`System.out` / `System.err` 就是普通静态字段——取自 Bootstrap 类 `java/lang/System`，类型 `Ljava/io/PrintStream;`，读出来是 `PrintStream` 实例，不再压 null 占位 |
| `0xb3` | putstatic | 仅用户类静态字段，写入前同样保证已初始化 |
| `0xb4` | getfield | 从**常量池点名的类**起沿父类链查字段（JVMS 5.4.3.2），再按声明类算槽位；`super.x` 因此拿到父类那个被遮蔽的字段。null 接收者抛 `NullPointerException` |
| `0xb5` | putfield | 同上，写入方向 |
| `0xbb` | new | 按类名加载任意用户类；实例槽位「父类字段在前、子类追加」，引用类型置 null，后接 `dup` + `invokespecial <init>` |

字段槽位公式：`slot = instance_base(声明类) + 该类内部序号`，`instance_base` 是整条父类链的实例字段总数——等价 HotSpot 的字段布局，父类在前，子类追加。解析从**常量池点名的类**开始（不是接收者的实际类），这是 `super.x` 与字段遮蔽能得到正确结果的前提：`A.x` 与 `B.x` 是两个不同的槽，指令里写的 owner 决定用哪个。静态字段按「声明类」的 `statics` 数组访问，`getstatic`/`putstatic` 触发的初始化也是声明类（JVMS 5.5），不是引用它的类。

字段访问标志按 AST 写出：`ACC_STATIC`、`ACC_FINAL`（接口字段按 JLS 9.3 隐式 `public static final`）。final 的「只能赋值一次」是 **csgc 编译期**检查（局部、`static final` 声明处初始化、实例 final 在本类构造器内一次），csgv 运行期不重复拦截——与 HotSpot 一样，字节码校验器/编译器才是 final 写保护的执行者。

实例对象带 `inst_class` 指针指向 `LoadedClass`，字段槽是 `ClValue` 数组；没有对象头、mark word 与哈希码。

### 方法调用

| Opcode | 助记符 | 说明 |
|--------|--------|------|
| `0xb6` | invokevirtual | **两步走**：先在常量池点名的类（含父链）里解析（JVMS 5.4.3.3），再**按接收者实际类重新查表选实现**（JVMS 5.4.6），等价 vtable 查表；选中 `ACC_NATIVE` 的方法时交给原生注册表（见下「原生方法」），没有任何按方法名特判的分支。接收者为 `null` 时在进入实现前抛 `NullPointerException` |
| `0xb7` | invokespecial | **静态绑定**：不按接收者类型分派。`Object.<init>` 只丢弃接收者；`<init>` 只在点名的类里找（构造器不继承，JLS 8.8）；`super.m()` / private 方法沿点名类的父链解析；`I.super.m()` 的常量池项是 `InterfaceMethodref`，解析起点就是点名的接口。接收者为 `null` 时抛 `NullPointerException` |
| `0xb8` | invokestatic | 建帧，`locals[0]` 为首个参数；调用前保证目标类已初始化。接口静态方法（Java 8+）同样走这条，引用是 `InterfaceMethodref`；无接收者，因此不做空指针检查 |
| `0xb9` | invokeinterface | 操作数 4 字节：`index` + `count` + `0`。解析从点名的接口出发（含父接口），选择从**接收者实际类**出发，找不到类实现时按**极大特化**挑接口默认方法（`iface_pick_default`）；选到 abstract 报错。接收者为 `null` 时抛 `NullPointerException` |
| `0xba` | invokedynamic | 首次执行时链接（读 `BootstrapMethods` → 引导方法句柄 → 建调用点并缓存），目前支持 `StringConcatFactory.makeConcatWithConstants` / `makeConcat` |

参数按描述符 `(...)` 倒序弹栈填入 `locals`。`invokevirtual` 命中 static 方法时报错，与 JVM 的校验行为一致。

调用上下文按 JLS 5.3 的基本类型宽化矩阵检查：例如 `byte/short/char → int/long/float/double`、`int → long/float/double`、`float → double` 可自动适配；`int → byte/short/char`、`long → int`、`double → float` 以及 `short ↔ char` 等窄化或非宽化转换必须在源码中显式 cast。与赋值上下文不同，可表示的 `int` 常量作为方法实参时也不允许隐式窄化。该规则同时用于固定实参、构造器实参和 varargs 打包元素。

`T...` 形参在类文件描述符中就是 `T[]`；可变参数调用在固定实参后生成数组长度、`newarray`/`anewarray`、`dup`、下标和对应 `xastore`。已覆盖 `B/S/C/I/J/F/D` 与引用类型、零个可变实参、直接传入数组以及数组 `for-each` 读取；重载选择仍是教学简化模型，尚未完整实现 JLS 的 strict/loose/varargs 分阶段解析与装箱重载。

实例调用的 `NullPointerException` 在方法/类解析完成、参数槽位计算后、进入 Java 或 native 实现前抛出；异常分发会丢弃当前调用帧操作数栈并把控制转到匹配的异常 handler，因此调用点无需逐个弹出参数。`invokestatic` 不依赖对象接收者，不适用该检查。

入口方法（`main`）的数组参数按「空数组」初始化而不是 null——与 `java` 一致：`args` 恒非 null，只是长度为 0，因此 `args.length` 合法。

#### 分派模型

四条 `invoke*` 的差别就是 JVM 分派模型的全部，csgv 一一对应：

| 指令 | 链接（解析） | 选择（分派） | 编译器什么时候发它 |
|------|--------------|--------------|--------------------|
| `invokevirtual` | 常量池 owner 的类层次里找方法，找不到即 `NoSuchMethodError` | 从**接收者实际类**出发向上找最近的声明；类链上没有才落到接口默认方法 | 普通实例方法调用（接收者静态类型是类） |
| `invokespecial` | 只在 owner 的类层次里找，之后**直接调用**；owner 是接口时用 `InterfaceMethodref` | 无（静态绑定） | `super.m()`、`I.super.m()`、`private` 方法、`<init>` |
| `invokestatic` | 同上 | 无 | `static` 方法（含接口静态方法） |
| `invokeinterface` | 点名的**接口**及其父接口里找方法（JVMS 5.4.3.4），找不到即 `NoSuchMethodError` | 先按类层次找（等于 vtable），类里没有才按**极大特化**挑默认实现（等于 itable） | 接收者静态类型是接口 |

`invokeinterface` 与 `invokevirtual` 的唯一差别在**链接起点**：前者从接口出发（只有接口及其父接口的方法表），后者从类出发。两者在运行期的「选择」是同一段代码——`select_impl`：沿接收者的 `inst_class` 找第一个同名同描述符的声明，没有才去接口闭包里挑默认实现。这正是 HotSpot 里 vtable 命中后再查 itable 的顺序，只是本实现每次沿链做符号匹配，不预生成 vtable/itable 数组。

接口默认实现不是「第一个命中的接口」，而是**极大特化（maximally-specific）**的那一个
（`iface_pick_default`，JVMS 5.4.3.3 / 6.5 invokeinterface）：收集整个接口闭包里所有
同签名非抽象方法，去掉「声明它的接口被另一个候选接口特化」的那些，正好剩一个才算选中。
`RRight extends RLeft`、两者都写了 `m()`、`class RJoin implements RLeft, RRight` 时，
`new RJoin().m()` 必须得到 `RRight` 的实现而不是 `RLeft` 的——这是 `default_related`
用例锁住的行为，也是编译期 `check_default_conflicts` 的另一面：若两个候选互不相关，
编译期就该报错；真让这种类跑起来，运行期报 `IncompatibleClassChangeError`。

`invokeinterface` 的 `count` 字节是「参数槽数 + 1」（含接收者），JVMS 6.5 要求它与描述符一致，第 4 个字节必须是 0；csgv 两者都校验，不一致直接报错——真实 JVM 由校验器在类加载阶段就拒掉。

`invokevirtual` 的选择从对象里存的 `inst_class` 指针出发，沿 `ensure_super` 链上溯，与 HotSpot 用 `Klass::_secondary_super_cache` / vtable 槽位做的是同一件事；本实现是「每次调用沿链查符号」，没有预生成 vtable 数组，语义等价而常数因子不同。分派前还会校验接收者确实是 owner 的子类型，否则报错——对应 JVM 的 `IncompatibleClassChangeError`。

`invokespecial` 对 `<init>` 特别要求**不沿父链上溯**：构造器不被继承，若上溯，`B` 的 `super()` 可能错误命中 `A` 的父类构造器。这也是 JVMS 4.10.1.9「未初始化对象的 `<init>` 只能指向本类或直接父类」在运行期的对应约束。

关于 private 方法用哪条指令要分两类看：

- **类的**私有实例方法：**Java 8 的 javac 发 `invokespecial`，Java 11 起（JEP 181
  nestmates）改发 `invokevirtual`**，因为同 nest 内的私有访问已被
  `NestHost`/`NestMembers` 属性放行，虚分派表里也查得到。csgc 沿用经典做法
  （`invokespecial`），语义完全合法，`java -Xverify:all` 与 HotSpot 都接受；两种产物
  在 csgv 上跑出的结果一致。
- **接口的**私有实例方法：只能用 `invokeinterface`。`InterfaceMethodref` 形式的
  `invokespecial` 在 JVMS 6.5 里要求目标接口是当前类型的**直接父接口**，而私有方法
  不属于任何父接口，规则上就堵死了。csgc 与 javac 一致发 `invokeinterface`，产物逐字节同构。

#### 原生方法（`ACC_NATIVE`，JVMS 2.6 / 4.6）

`native` 方法在 class 文件里只有方法头、**没有 Code 属性**，实现由执行引擎提供。csgv 拿一张按 `(owner, name, desc)` 查的注册表当实现来源：

| 环节 | 行为 |
|------|------|
| 类文件形态 | `access_flags |= ACC_NATIVE (0x0100)`，无 `Code`；csgc 因此不为它算 `max_stack`，StackMap 预扫也跳过 |
| 分派时机 | 四条 `invoke*` 解析出目标后先看 `ACC_NATIVE`：命中 → 原生实现；否则才判 abstract / 缺 Code 报错 |
| 调用约定 | 接收者与实参留在**调用者的操作数栈**上（与普通调用一致），原生实现按描述符自己弹；`void` 方法不压返回值，有返回值的方法（如 `String.length()I`）由实现把一个结果值压回调用者栈。调用点 PC 会传入原生实现，供其抛出可捕获异常时定位异常表 |
| 查不到 | `csgv: unsupported native method <类>.<名><描述符>` 并终止——不静默当成空方法 |
| 静态 native | 接口已留 `has_receiver=0` 路径（S2 表里没有条目） |

**没有 JNI**：不加载外部库、不调 `System.loadLibrary`/`RegisterNatives`，注册表就是全部实现。

当前表里只有 `java/io/PrintStream` 的 `print`/`println` 族（`()V`、`(Ljava/lang/String;)V`、`(I)V`、`(J)V`、`(F)V`、`(D)V`、`(Z)V`、`(C)V`、`(Ljava/lang/Object;)V`）。它们共用一份实现 `native_printstream`：

- **流的选择**：从接收者实例里读 `fd` 字段，`2` → `stderr`，其余 → `stdout`。这正是 `System.out` 与 `System.err` 的唯一差别——两个字段各持一个 `PrintStream`（`new java.io.PrintStream(1)` / `(2)`，由 `System.<clinit>` 建立）。
- **排版**：`Z`→`true`/`false`；`C`→单字符；`B`/`S`/`I`→`%d`；`J`→十进制（`PRId64`）；`F`/`D`→`%.9g`；引用类型先看对象种类——`String`/`Class`/`MethodType`/`MethodHandle` 打 `text`，实例打**类名**（不调 `toString`），`null` 打 `null`。
- 方法名以 `println` 开头则补换行；每次输出后 `fflush`，保证与 stderr 交错时的顺序。

`java/lang/String` 是第二组注册 native：

| 描述符 | 语义 |
|--------|------|
| `length()I` | 返回 `value` 数组长度（UTF-16 code units） |
| `equals(Ljava/lang/Object;)Z` | 同句柄快速为真；非 String/`null` 为假；否则逐 code unit 比较 `value` |
| `hashCode()I` | JDK 公式 `h = 31h + c`，按 Java `int` 回绕 |
| `charAt(I)C` | 下标越界（含负数）时在调用点抛出 `java/lang/StringIndexOutOfBoundsException`；成功时把 UTF-16 单元作为 int 压栈，方法描述符返回 `C` |

String 运行时对象是普通 `OBJ_INSTANCE`：`inst_class` 为 `java/lang/String`，`value` 字段指向 `OBJ_CHAR_ARRAY`；VM 另保留一份 UTF-8 文本缓存供打印、拼接 recipe 和异常排版使用。`ldc` 与 String `ConstantValue` 按文本全局驻留去重，`makeConcat*` 结果是新的非驻留实例。

两个引导类的形态（源码 [`rt/java/lang/System.java`](../rt/java/lang/System.java)、[`rt/java/io/PrintStream.java`](../rt/java/io/PrintStream.java)、[`rt/java/lang/String.java`](../rt/java/lang/String.java)）：

```java
package java.io;
public class PrintStream {
    private int fd;                       // 1=stdout，2=stderr
    public PrintStream(int target) { this.fd = target; }
    public native void println();         // 另含 String/I/J/F/D/Z/C/Object 与 print 同族
}

package java.lang;
public final class System {
    public static final java.io.PrintStream out = new java.io.PrintStream(1);
    public static final java.io.PrintStream err = new java.io.PrintStream(2);
}
```

csgc 侧：新增 `native` 修饰符（`abstract`+`native`、接口里 `native`、带体 `native`、构造器上 `native` 都报错），以及**点分全限定名**（`java.io.PrintStream` 可作类型、可 `new`；也支持 `import` 后的简单名，见下文）。`System.out.println(x)` 保留为语法糖（`AST_ST_PRINT`），但产出的字节码就是 `getstatic java/lang/System.out` + `invokevirtual java/io/PrintStream.println(<desc>)V`，与 javac 逐条一致；语法糖现在支持 `out`/`err` × `print`/`println` 四种组合与无参形式。

标量 `char` 使用 JVM 的 int 操作数栈和局部变量槽：源码类型/字段/方法描述符为 `C`，局部读写仍发 `iload`/`istore`，算术运算按 Java 二元数值提升得到 `int`。字符字面量在 parser 解码 UTF-8/转义后复用 `AST_EX_CHAR → EX_INT`；`println(char)` 选择 `(C)V`。`char[]` 的数组存取使用 `caload`/`castore`，AST/IR 元素类型保留为 `char`（`byte[]`/`short[]` 同理保留 `byte`/`short`），只是 JVM 栈上值仍为 int；因此拼接、打印和赋值适配能区分字符与整数，而数组字节码保持不变。

#### 编译器侧：构造器链（JLS 8.8 / 12.5）

构造器在 AST 里就叫 `<init>`（`AstMethod.is_ctor`），构造器调用则是一条**真正的语句** `AST_ST_CTOR_CALL`，不是普通方法调用节点。整条链分三步落地，与 javac 的分工一致：

1. **sema 规范化**（`normalize_ctors`）：类没有声明任何构造器时补一个默认构造器（访问级别与类相同，JLS 8.8.9）；每个构造器首句必须是 `super(...)`/`this(...)`，否则**隐式插入无参 `super()`**（JLS 8.8.7）；`super(...)` 出现在非首句时直接报错。
2. **sema/typecheck 解析目标**：`this(...)` 在本类的 `<init>` 里挑，`super(...)` 在直接父类的 `<init>` 里挑（构造器不继承），按实参类型做适用性判定；`this(...)` 指向自己时报 `recursive constructor invocation`。父类若是 `java/lang/Object` 则只接受 `()V`。
3. **Lower 落字节码**（`ST_CTOR_CALL`）：`aload_0` + 实参 + `invokespecial <owner>.<init>`，其中 owner 对 `super(...)` 是直接父类、对 `this(...)` 是本类——这正是 JVMS 4.10.1.9 的约束。

实例字段初值（`int x = 5;`）不是构造器语句，而是由 Lower 插在**构造器调用之后**：`super()` 返回后、构造器体之前（JLS 12.5）。走 `this(...)` 转发的构造器**不插**这段代码——初值只在被转发到的那个构造器里执行一次，否则会重复初始化。javac 的做法完全相同。

所以 `class C extends B { int c; C(int v) { super(v + 1); c = v; } }` 的 `<init>(I)V` 与 javac 逐条一致：

```
aload_0; iload_1; iconst_1; iadd; invokespecial B.<init>(I)V
aload_0; iload_1; putfield C.c:I
return
```

#### 编译器侧：访问控制（JLS 6.6）

`AstAccess` 四值（package / public / protected / private）解析时落在成员与类上，`sema` 的 `access_allowed` 按 JLS 6.6.1/6.6.2 判定，拒绝时给出与 javac 相同的措辞：

```
Vault.java:4: error: secret has private access in Vault
Vault.java:4: error: reveal() has private access in Vault
```

编译单元可以写 `package a.b;` 与 `import` 声明：`parser` 把 `package` 点分名归一成二进制前缀（`a/b`）存进 `AstProgram.pkg`，把每条 `import` 以源码点分名存进 `AstProgram.imports`（单类型 `a.b.C` 与按需 `a.b` 两种，带源码行列）。随后 `resolve_unit_names()`（`src/compiler/names.c`）在 `sema` 之前校验 import 并扫描一遍 AST，把源码里的**简单类名**改写成二进制名。解析顺序按 JLS 6.5.5 的教学子集：本编译单元声明 → 单类型导入 → 同包（`<pkg>/X` 能在 classpath 上找到）→ 按需导入（`a/b/X` 在 `CSG_BOOTSTRAP` 根或 classpath 上存在；隐式 `java.lang` 按同一条按需导入处理，多个按需导入命中不同类时报 `reference to X is ambiguous`）→ 默认包（兼容既有用例）；未命中的保留原名，由 `sema` 报「unknown class」。import 的合法性检查：单类型导入的类必须在 Bootstrap/classpath 上存在（`cannot find class ...`），按需导入的包目录必须存在（`package ... does not exist`），单类型导入与单元声明同名冲突（`X is already defined in this compilation unit`）、与另一单类型导入同名不同类冲突（`a type with the same simple name ... is already imported`），同一类型的重复单类型导入合法；`import static` 明确报 `static import is not supported`。同一单元内 `same_package` 按最后一个 `/` 之前的前缀比较，包可见与 protected 的「同包」分支因此有了真实语义。**不做** `import static` 与嵌套类；包名只影响二进制名与输出目录，不改变访问控制里的其它分支。写出 class 文件时按同一套值翻译成 `ACC_PUBLIC` / `ACC_PRIVATE` / `ACC_PROTECTED`（包可见则三个位都不置），`javap -p` 与 javac 的产物逐项一致；包内多类按 `ensure_parent_dirs()` 自动建目录。

**编译期 classpath、平台模式与模块批编译（P0）**：编译期读取统一走 `src/classfile/classpath.c`（`cp_read_class`/`cp_has_class`/`cp_has_package`），支持目录、`.jar`/`.zip`、`.jmod`（含 jmods 目录展开），ZIP 中央目录 + stored/deflate（内置 raw inflate），JMOD 按 4 字节前置头偏移读取；可容忍 CP tag 15–20 与未知属性。`csgc --platform jdk17` 读取 `CSG_JDK17` 或 `JAVA_HOME` 下 `jmods`；`--platform <目录>` 可使用 `scripts/p0-jdk-scan.py` 按源码/依赖扫描生成的裁剪 JDK17 视图 `build/deps/jdk17-used`（仅编译期平台元数据，不入教学 `rt`/产物）；不传时保持教学 `CSG_BOOTSTRAP`/`build/rt/bootstrap`。`--module <srcroot>` 递归收集 `.java`，每文件独立解析、按声明二进制名建模块源符号索引后统一解析名字与 import，再合并为一个 `AstProgram` 走既有 sema/lower/codegen，按 `<out>/<binary_name>.class` 写包目录；`--parse-only` 只做解析并输出 `module parse summary`；`--parameters` 为有参数方法/构造器写出 `MethodParameters` 属性。

#### 编译器侧：classpath 外部类的方法、构造器与字段（JLS 15.9 / 15.12 / 18 子集）

当成员所属类型是 classpath / Bootstrap 上的外部类（二进制名不在本编译单元的 `AstProgram` 里，例如 `import java.io.PrintStream;` 后的 `PrintStream` 或用户先编译好的另一个类），`sema` 读取该类的 `.class` 文件并按描述符解析：

- **方法沿层次查找**：按 `LOOK_EXACT → LOOK_VARARGS → LOOK_ARITY → LOOK_ANY` 顺序，在本类、`super_class` 链、`interfaces` 图上做深度优先查找（JVMS 5.4.3.3 / 5.4.3.4）；每层按需 `cf_read`，跳过 `ACC_BRIDGE` 桥方法，并用深度上限防止损坏的类文件成环。静态方法只匹配 `ACC_STATIC` 候选，实例调用命中静态方法时仍报 `static method called on instance`。类、字段和方法的可选 `Signature` 属性会解析到 `signature_index`，但当前调用解析仍以擦除后的描述符为准。
- **重载与实参**：把方法描述符解析成 `AstTypeRef` 参数表（`ty_from_desc_at`，支持基本类型、引用类型与最多三维数组），复用本单元同款的 `params_applicable` / `check_args_against` / `adapt_invocation_expr`：按实参类型选精确重载、调用上下文只合成宽化转换、支持 `ACC_VARARGS` 打包；错误措辞与本地方法调用一致（`wrong number of arguments`、`argument type mismatch`、`static method called on instance`、`unknown method call`）。
- **访问控制与分派**：把 class 文件的 `public/protected/private/包可见` 映射回 `AstAccess` 走 `access_check`；普通类接收者发 `invokevirtual`，静态方法发 `invokestatic`，接收者静态类型本身是接口时发 `invokeinterface`（`owner_iface`）。类接收者继承到的接口默认方法仍使用类形式的 `Methodref` + `invokevirtual`，由 csgv 的默认方法选择兜底；`String` 的 `length()`/`substring()` 等也统一走这条路径，不再有 `rt` 特判。
- **构造器**：`new Ext(args)`、外部父类的 `super(args)` 以及本单元的 `this(...)`/`super(...)` 只在目标类自身查找 `<init>`（构造器不继承），复用同一套实参适用性、宽化和访问检查；`new` 还会依据类访问标志拒绝接口/抽象类实例化。命中描述符写入 `new_object.desc` 或 `ctor_desc`，codegen 发 `invokespecial .../<init>`。直接把数组传给 varargs 形参时按精确数组类型匹配，不重新打包；松散多实参从固定形参个数开始生成数组包装，csgc 写出方法时同时设置 `ACC_VARARGS`。
- **字段**：`obj.f`、`Type.STATIC_F`、`obj.f = v`、`Type.STATIC_F = v` 与 `+=` 等复合赋值会在当前类、super 链和父接口中查找 `FieldInfo`，把字段描述符转成 `AstTypeRef`，并把真正声明类写入 `field.decl_owner` / `field_owner`。codegen 因而发 `getfield`/`putfield` 或 `getstatic`/`putstatic`；同时检查字段可见性、静态/实例访问方式、外部 `final` 字段写保护和赋值类型。
- **仍简化**：csgc 源码还不能声明泛型类/方法/字段，也不做调用点泛型类型推断、类型实参替换和桥方法生成；外部类实现接口时的抽象方法实现完整性检查、外部类字段的确定赋值与反射相关语义仍不完整。

#### 编译器侧：接口与抽象类（JLS 8.1.1 / 9.1）

`interface` 与 `class` 在 AST 里是同一种节点（`AstClass`），靠 `is_interface` /
`is_abstract` 区分；两者都进入同一张类型表，因此子类型判定只有一条规则：
「沿 `super` 链走一遍，再对链上每个类型的直接接口递归」（`class_is_sub_rec`），
这就是 JLS 4.10.2 的子类型定义。`implements` 列表与接口的 `extends` 列表都存在
`AstClass.ifaces` 里，类的 `super` 与接口的父接口图互不混淆。

编译期要做四件真实编译器必须做的事：

1. **默认方法与显式修饰符**。接口里没有方法体（`;`）的方法就是 `public abstract`；
   有方法体但不是 `default`/`static`/`private` 时报 `interface abstract methods
   cannot have body`；类里有方法体缺失却没写 `abstract` 时报 `missing method body,
   or declare abstract`。接口方法隐式 `public`（JLS 9.4），接口字段隐式
   `public static final`（JLS 9.3），都在解析阶段补齐，写出时落成 `ACC_PUBLIC` /
   `ACC_PUBLIC|ACC_STATIC|ACC_FINAL`。
   接口私有方法（Java 9，JLS 9.4）是唯一「必须写 private 又必须有方法体」的成员，
   因此修饰符组合被单独检查，措辞照抄 javac：
   `illegal combination of modifiers: abstract and private` /
   `: private and default` / `: abstract and static`、
   `modifier protected not allowed here`、`modifier final not allowed here`
   （接口字段写 `final` 反而是合法的——本来就是 final，重复声明不算错）。
2. **抽象方法实现检查**（`check_abstract_impl`）。具体类必须为「类继承链上的每个
   abstract 声明」和「所有传递父接口里的每个 abstract 声明」提供具体实现；抽象声明
   会挡住父类的实现（`has_concrete_impl` 遇到 `abstract` 直接判定未实现）。诊断措辞
   与 javac 一致：`KIncomplete is not abstract and does not override abstract method
   run(int) in KTask`。接口与 `abstract class` 跳过这项检查。
3. **默认方法冲突检查**（`check_default_conflicts`，JLS 9.4.1.3）。两个**无关**的父接口
   给了同签名的默认实现时，类型必须自己覆写一个，否则报
   `types UA and UB are incompatible; class DefaultConflict inherits unrelated
   defaults for m() from types UA and UB`（接口则是 `interface X inherits ...`）。
   只保留「极大元」——被更具体的子接口覆写掉的声明不算：`RRight extends RLeft` 两个都
   写了 `m()` 不冲突，子接口胜出；`class C implements RLeft, RRight` 合法，`C.m()`
   得到 `RRight` 的实现。这条规则和运行期的极大特化选择是同一件事的两端（见下文
   `select_impl`）。
4. **不能实例化抽象类型**（JLS 15.9.1）：`new` 的目标是接口或 `abstract class` 时报
   `NShape is abstract; cannot be instantiated`。

类文件侧三处差别：类标志写 `ACC_INTERFACE|ACC_ABSTRACT`（接口不置 `ACC_SUPER`，
`super_class` 恒为 `Object`）；`interfaces_count` + `interfaces[]` 写直接父接口；
抽象方法只写方法头、**没有 Code 属性**（JVMS 4.6），因此也不生成 `StackMapTable`。

把接收者的**静态类型**当作常量池 owner（JVMS 4.4.2 的 qualifying type）是同一个
决定的两面：静态类型是接口 → `invokeinterface` + `InterfaceMethodref`（tag 11），
是类 → `invokevirtual` + `Methodref`（tag 10）。javac 正是这么做的，例如
`IShape s; s.area()` 编译成 `invokeinterface IShape.area:()I, count=1`，而
`IRect r; r.area()` 编译成 `invokevirtual IRect.area:()I`——后者的常量池 owner 是
`IRect`（哪怕方法真正声明在父类或接口里），由 JVMS 5.4.3.3 的解析顺序去找到它。

#### `I.super.m()`：接口默认方法的非虚调用

`PB.super.name()` 这类写法（JLS 15.12.1）在 AST 里是独立的 `AST_EX_IFACE_SUPER`
节点——它**不是值**，只是「以接口 I 看待的 this」，和 `super` 完全同构，因此 Lower
只需要落 `aload_0`。它和前文那条 qualifying-type 规则一起决定字节码：

```
public String callMid() { return WLayer.super.name(); }

0: aload_0
1: invokespecial #9   // InterfaceMethod WLayer.name:()Ljava/lang/String;
4: areturn
```

三条约束都是 javac 原话：

- owner 是**写出来的那个接口**（`WLayer`），不是真正声明 `name` 的祖先接口；
- 必须是 `invokespecial` + `InterfaceMethodref`——`super.m()` 那条 `invokevirtual`
  路径在这里用不了，因为接口不是父类；
- I 必须是当前类型的**直接**父接口，且出现在实例上下文里，否则
  `not an enclosing class: I`（`IA.super.m()` 里 `IA` 只是传递父接口也算错，
  javac 同样这么判）；
- 目标是抽象方法时报 `abstract method m() in JA cannot be accessed directly`；
  静态接口方法不能经 `I.super.m()` 调用，私有方法继续走普通访问检查。
- `I` 也可以是 classpath 上的外部接口：sema 校验当前类的直接 `implements` 列表和
  `.class` 接口标志，按外部方法描述符检查实参/varargs/访问权限，并把源码写出的 `I`
  作为 `InterfaceMethodref` owner；最终仍是 `invokespecial`。

这也是 `invokespecial` 在 JVM 里少见的第三种用法：构造器链（`Methodref`）、
`super.m()`（`Methodref`）、`I.super.m()`（`InterfaceMethodref`）。csgv 侧不需要
额外逻辑——`method_owner` 的第一站就是点名的接口本身，命中即静态绑定。

接口私有实例方法则**不能**用 `invokespecial`：JVMS 6.5 要求 `InterfaceMethodref`
形式的 `invokespecial` 指向当前类型的直接父接口，而私有方法不属于任何父接口。
javac 因此对接口私有方法发 `invokeinterface`（类私有方法仍是 `invokespecial`，
记录在下面的语义差异里）：

```
default String describe() { return tag() + ":" + wrap(name()); }

0: invokestatic  #1   // InterfaceMethod tag:()Ljava/lang/String;
5: invokeinterface #7,  1   // InterfaceMethod name:()Ljava/lang/String;
10: invokeinterface #10, 2  // InterfaceMethod wrap:(Ljava/lang/String;)Ljava/lang/String;
```

写出时接口私有方法只置 `ACC_PRIVATE`（JVM 要求接口方法恰好是 public 或 private
之一），`javap -p` 与 javac 逐项一致。

类文件侧三处差别：类标志写 `ACC_INTERFACE|ACC_ABSTRACT`（接口不置 `ACC_SUPER`，
`super_class` 恒为 `Object`）；`interfaces_count` + `interfaces[]` 写直接父接口；
抽象方法只写方法头、**没有 Code 属性**（JVMS 4.6），因此也不生成 `StackMapTable`。

把接收者的**静态类型**当作常量池 owner（JVMS 4.4.2 的 qualifying type）是同一个
决定的两面：静态类型是接口 → `invokeinterface` + `InterfaceMethodref`（tag 11），
是类 → `invokevirtual` + `Methodref`（tag 10）。javac 正是这么做的，例如
`IShape s; s.area()` 编译成 `invokeinterface IShape.area:()I, count=1`，而
`IRect r; r.area()` 编译成 `invokevirtual IRect.area:()I`——后者的常量池 owner 是
`IRect`（哪怕方法真正声明在父类或接口里），由 JVMS 5.4.3.3 的解析顺序去找到它。

接口常量（`int LIMIT = 7;`）与「经类型名访问静态字段」（`CConfig.LIMIT`、
`CCounter.total = 5`）一起打通：sema 把 `Type.NAME` 解析成「静态字段 + 声明类」，
Lower 直接落 `getstatic`/`putstatic`，owner 是**声明它的那个接口**——这决定了
`ensure_initialized` 初始化的是谁（JVMS 5.5），也是接口 `<clinit>` 能跑起来的前提。
实现类里不加限定地写 `LIMIT` 同样合法：字段查找会沿接口图继承这些常量（JLS 8.5）。

### 动态调用（invokedynamic）

`0xba` 后面的两个字节按 JVMS 必须为 0，读到非 0 直接报错。相关常量池项解析链是：

```
CONSTANT_InvokeDynamic → bootstrap_method_attr_index → BootstrapMethods[i]
   → CONSTANT_MethodHandle(kind=6 REF_invokeStatic) → CONSTANT_MethodRef → 引导方法
   → 参数列表（javac 用第 0 个 String 参数承载 recipe）
```

静态参数按 JVMS 解析：支持 `String`、`Integer`、`CONSTANT_MethodType(16)` 与 `CONSTANT_MethodHandle(15)`；`LambdaMetafactory` 需要后两者。

链接结果按**常量池下标**缓存在 `LoadedClass.call_sites`，与 HotSpot 的 `ConstantPoolCacheEntry` 等价：引导方法只跑一次，之后每次执行都是直接调用目标；链接失败也缓存，不重复报同一份错误。

`makeConcatWithConstants` 的 recipe 按 JDK 规范解释：`\u0001` 占位一个动态参数（按描述符类型转成文本，`int`/`long` 用十进制，`float`/`double` 用 `%.9g`，`boolean` 用 `true`/`false`、引用为 null 时输出 `null`），`\u0002` 占位 `BootstrapMethods` 里的静态常量。recipe 的占位符个数必须与调用点描述符的参数个数、静态常量个数分别相等，否则在链接期报错——与 JDK 抛 `StringConcatException` 的时机一致。`J`/`D` 在操作数栈占两槽，弹参时按类别 2 处理。

`LambdaMetafactory.metafactory` 已实现（M4）：链接期读取 `samMethodType`、`implMethod`、`instantiatedMethodType` 三个静态参数，在 VM 内合成一个实现返回接口的代理类；捕获参数作为代理对象字段，SAM 方法把字段与参数转发到 `implMethod`（支持 `REF_invokeStatic`/`invokeVirtual`/`invokeSpecial`/`invokeInterface`/`newInvokeSpecial`）。只支持 `metafactory`；`altMetafactory`、桥方法、marker 与序列化未实现。代理类不写回磁盘，只存在于 `LoadedClass` 数组里。

csgc 对 lambda 表达式生成同类 `private static` 合成方法（捕获值 + SAM 形参 → SAM 返回），并以 `REF_invokeStatic` 作为实现句柄；方法引用直接使用目标方法的句柄，绑定接收者作为捕获参数。

---

## 二、未实现

按「读 javac 产物还缺什么」到「语言能力扩展」排序。

### T3 其它（暂时不影响本课程用例）

| 范围 | 说明 |
|------|------|
| 四维及以上数组 | `new T[…][…][…][…]` 与 `T[][][][]` 未做 |
| `0xc4` | wide：超过 255 的局部变量槽 |
| `0xc8`、`0xc9` | goto_w / jsr_w：超长跳转 |
| `0xa8`、`0xa9` | jsr / ret：已废弃的子程序跳转 |

---

## 三、与 JVM 的语义差异

L0/L1 已定稿差异（ConstantValue / finally×return·break 永久简化 / 覆写只比参数；数组协变已支持）以根目录 [`README.md`](../README.md)「已知语义差异」为准；下列为运行时与其它长期差异。

1. **异常机制为教学子集。** 已有 `exception_table`、`athrow`、try/catch/finally/throw、multi-catch、try-with-resources、`throws` 基础检查、`synchronized`（单线程可重入）与 `java/lang` 下的异常层次（`Throwable` → `Exception`/`Error` → `RuntimeException` 及各子类，含 `String` 消息构造器）；`finally` 为复制块 + `catch_type=0`，无 `jsr`；带 `finally` 时禁止 `return`/`break`/`continue` 穿过（**永久简化**，见 README）。TWR 关闭异常抑制（`addSuppressed`）未实现、无 JNI 异常约定、无多线程 monitor。
2. **接口与转型。** `checkcast`/`instanceof` 覆盖本单元类、`Object`/`String` 与教学子集数组（引用数组支持组件子类型协变）；覆写只按「同名 + 同参数类型」，不检查返回类型兼容。默认方法冲突只报第一对。
3. **基本类型与类别 2。** `Value` 含 `int` / `long` / `float` / `double` / `ref` / `null` / `TOP`；`byte`/`short`/`char` 在运行时复用 int 值，`long`/`double` 占两槽，`float` 单槽。已支持一至三维数组及 `B/S/C` 数组元素描述符。
4. **类加载为教学双亲委派（L2a）。** Bootstrap → Application：`java/*` 只由 Bootstrap 定义（引导根目录里的任意类均可加载；`java/lang/Object` 仍由 VM 合成、不落磁盘，其余 `java/lang/*`（含 `String`）与 `java/io/PrintStream` 来自 `CSG_BOOTSTRAP` 根下的真实 class 文件，源码见 `rt/`）；App 从不从 `-cp` 加载引导名。生命周期拆成 Load → Prepare（静态默认值）→ Initialize（先超类再 `<clinit>`）；符号解析仍懒（首次用时）。无完整校验器、无真实 JDK/`rt.jar`；`String` 第一阶段已是带 `char[] value` 的真实实例，但只实现少量 native 方法，完整 JDK String API 仍缺失。
5. **没有 GC。** `HEAP_CAP` 固定，进程退出时统一释放，不做可达性分析。
6. **ConstantValue：csgc 不写，csgv 在 Prepare 读取并应用。** csgc 的 `static final` 仍走 `<clinit>` + `putstatic`。javac 产物的 `ConstantValue`（`I/J/F/D/String`）在准备阶段写入静态槽，故无 putstatic 的 `getstatic` 也可读到。`ldc` Class 支持引用类型与数组；基本类型 / `void` 的 `.class` 与 javac 一样走 `Wrapper.TYPE`（csgv 特判），不用 `ldc "I"`。MethodType / MethodHandle 可 `ldc` 压栈并 `println`，不实现 `invoke*`。
7. **原生方法用注册表代替 JNI（S2）。** `ACC_NATIVE` 方法由 csgv 内建的 `(owner, name, desc)` 表实现，不加载外部库、不认 `RegisterNatives`；表外的方法报 `csgv: unsupported native method ...` 后终止。目标类、方法名、描述符必须逐字匹配——换一个描述符（例如多一个重载）就等于没有实现。
8. **打印排版是教学子集。** `PrintStream.print*` 直接按描述符排版（见上「原生方法」）：浮点走 `%.9g`（不是 `Double.toString` 的最短往返表示），实例打类名（不调 `toString`），无 `printf`/`format`、无 `Charset`、无 `System.in`、无自动 `flush` 策略（每次输出后直接 `fflush`）。

## 四、运行时限制

| 项 | 值 | 说明 |
|----|----|------|
| 每帧操作数栈 | Code.`max_stack` | 按方法动态分配；压栈超过声明容量报错 |
| 每帧局部变量 | Code.`max_locals` | 按方法动态分配 |
| `FRAME_CAP` | 64 | 调用深度上限 |
| `HEAP_CAP` | 512 | 堆对象上限（含字符串与数组） |

L2b：帧槽位已按 `max_stack` / `max_locals` 分配；`StackMapTable` 与执行共用同一套声明容量。`wide` / `goto_w` 仍未做。

## 五、核对方式

表的行数应与 VM 的 `case` 分支数一致：

```sh
grep -o 'case 0x[0-9a-f][0-9a-f]' src/vm/vm.c | sort -u | wc -l    # 与「已实现」条数对照
```

新增指令时同时改四处：`vm.c`（执行）、`csgp.c`（反汇编）、`classfile/stackmap.c`（帧推导，仅当 csgc 会产出该指令）、本文件。
