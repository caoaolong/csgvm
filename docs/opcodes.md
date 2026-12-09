# csgv 字节码指令参考

本文件是 csgv 指令支持范围的唯一清单，状态以代码为准：

- 执行：[`src/vm/vm.c`](../src/vm/vm.c) 的 `exec_loop`
- 产出：[`src/compiler/codegen.c`](../src/compiler/codegen.c) 与 [`src/classfile/classfile.c`](../src/classfile/classfile.c)

统计：JVMS 定义 **202 条**，本 VM 实现 **81 条**，其中 csgc 会产出 66 条（`nop` 与「读 javac 产物必需」那批不产出）。
csgv 已经能执行 javac 编译的循环、分支、返回引用、`args.length` 与字符串拼接一类程序；剩余差异见「未实现」。

---

## 一、已实现（81 条）

### 常量与栈操作

| Opcode | 助记符 | 说明 |
|--------|--------|------|
| `0x00` | nop | 空操作；csgc 不产出，保留以对齐 JVMS |
| `0x01` | aconst_null | 压入 null；csgc 用 `getstatic` 占位 |
| `0x02` | iconst_m1 | 压入 -1 |
| `0x03`–`0x08` | iconst_0 … iconst_5 | 压入 0…5；布尔字面量走 `0x03`/`0x04` |
| `0x10` | bipush | `int8` 立即数 |
| `0x11` | sipush | `int16` 立即数（大端） |
| `0x12` | ldc | `u1` 常量池下标；仅 Integer 与 String |
| `0x13` | ldc_w | 同上，`u2` 常量池下标（javac 在池超过 255 项时使用） |
| `0x57` | pop | 弹出栈顶一项 |
| `0x58` | pop2 | 连弹两项（本 VM 无 `long`/`double`，不会遇到类别 2 值） |
| `0x59` | dup | 复制栈顶一项（用于 `new` 后保留引用） |
| `0x5a`–`0x5f` | dup_x1 / dup_x2 / dup2 / dup2_x1 / dup2_x2 / swap | 单字语义下按 JVMS 定义实现；类别 2 的变体行为不适用 |

栈操作全部按「单字值」实现：`pop2` 等价于连弹两个，`dup2*` 按两个单字复制。`long`/`double` 本身不在支持范围内。

### 局部变量

| Opcode | 助记符 | 说明 |
|--------|--------|------|
| `0x15` | iload | `u1` 槽位，压入局部变量 |
| `0x19` | aload | 同上，引用语义（实现与 iload 完全一致） |
| `0x1a`–`0x1d` | iload_0 … iload_3 | 免操作数快表形式 |
| `0x2a`–`0x2d` | aload_0 … aload_3 | 同上 |
| `0x36` | istore | `u1` 槽位，弹出并写入 |
| `0x3a` | astore | 同上，引用语义 |
| `0x3b`–`0x3e` | istore_0 … istore_3 | 快表形式 |
| `0x4b`–`0x4e` | astore_0 … astore_3 | 同上 |
| `0x84` | iinc | `u1` 槽位 + `int8` 增量；javac 用它实现 `i++` / `i--` |

VM 用统一的 `Value`（`int` / `ref` / `null` 三种 kind）表示所有槽位，因此 iload 与 aload、istore 与 astore 的实现没有区别，类型检查交给编译器与 StackMapTable。

### 数组

| Opcode | 助记符 | 说明 |
|--------|--------|------|
| `0x2e` | iaload | 弹出下标与数组引用；越界、null、非 `int[]` 均报错 |
| `0x32` | aaload | 仅 `String[]`；元素为空槽时压入 null |
| `0x4f` | iastore | 同上，写入方向 |
| `0x53` | aastore | 元素必须是 String 或 null，否则报错 |
| `0xbc` | newarray | `atype` 只接受 10（int）；负长度报错 |
| `0xbd` | anewarray | 只接受 `java/lang/String` |
| `0xbe` | arraylength | null 或非数组报错，不再压回数组引用 |

数组对象统一落在 VM 堆表里（`int[]` 与 `String[]` 两种 kind），没有多维数组与基本类型数组的其它元素类型。

### 整数运算

| Opcode | 助记符 | 说明 |
|--------|--------|------|
| `0x60` | iadd | |
| `0x64` | isub | |
| `0x68` | imul | |
| `0x6c` | idiv | 除零直接终止进程；`INT32_MIN / -1` 按 JVM 规则返回 `INT32_MIN` |
| `0x70` | irem | 除零同上；`INT32_MIN % -1` 返回 0 |
| `0x74` | ineg | 按无符号取负，避免 `INT32_MIN` 的 UB |

已覆盖负数字面量的两种路径：`iconst_m1` 与 `bipush`/`sipush` 的符号扩展。`ishl`/`iand`/`ixor` 等位运算**未实现**。

### 分支与跳转

| Opcode | 助记符 | 说明 |
|--------|--------|------|
| `0x99` | ifeq | 弹出栈顶与 0 比较 |
| `0x9a` | ifne | 同上 |
| `0x9b`–`0x9e` | iflt / ifge / ifgt / ifle | 弹出栈顶与 0 比较；javac 判 `x < 0` 走这里 |
| `0x9f`–`0xa4` | if_icmpeq / ne / lt / ge / gt / le | 弹出两个 int 比较 |
| `0xa7` | goto | `int16` 偏移；无 `goto_w` |

偏移按 `当前指令起始 pc + offset` 计算，目标必须落在 `[0, code_len)` 内。csgc 把比较都编成 `if_icmp*`，`iflt` 等四条是读 javac 产物时补上的。

### 返回

| Opcode | 助记符 | 说明 |
|--------|--------|------|
| `0xac` | ireturn | 弹出返回值交给调用者；入口帧无调用者时打印 `Result: <v>` 并结束 |
| `0xb0` | areturn | 返回引用；入口帧无调用者时打印 `Result: <reference>` |
| `0xb1` | return | 入口帧直接结束进程 |

返回引用（String / 数组 / 对象）已支持，javac 编译的 `static String f() { return "hi"; }` 可直接执行。

### 字段与对象

| Opcode | 助记符 | 说明 |
|--------|--------|------|
| `0xb2` | getstatic | `System.out` 压 null 占位；用户静态字段先 `ensure_initialized`（触发 `<clinit>`）再按槽位读取 |
| `0xb3` | putstatic | 仅用户类静态字段，写入前同样保证已初始化 |
| `0xb4` | getfield | 从对象实际类起**沿父类链**查字段；null 接收者报错 |
| `0xb5` | putfield | 同上，写入方向 |
| `0xbb` | new | 按类名加载任意用户类；实例槽位「父类字段在前、子类追加」，引用类型置 null，后接 `dup` + `invokespecial <init>` |

字段槽位公式：`slot = instance_base(声明类) + 该类内部序号`，`instance_base` 是整条父类链的实例字段总数——等价 HotSpot 的字段布局，父类在前，子类追加。静态字段按「声明类」的 `statics` 数组访问，`getstatic`/`putstatic` 触发的初始化也是声明类（JVMS 5.5），不是引用它的类。

实例对象带 `inst_class` 指针指向 `LoadedClass`，字段槽是 `ClValue` 数组；没有对象头、mark word 与哈希码。

### 方法调用

| Opcode | 助记符 | 说明 |
|--------|--------|------|
| `0xb6` | invokevirtual | `println` 特判直接打印（int / boolean / String）；其余按常量池 owner 建帧调用，方法**沿父类链解析**（JVMS 5.4.3.3），但仍**不按接收者实际类型选实现** |
| `0xb7` | invokespecial | `Object.<init>` 只丢弃接收者；用户 `<init>` 建帧，`locals[0]` 为接收者；构造器里调的父类 `<init>` 必须是直接父类（JVMS 4.10.1.9） |
| `0xb8` | invokestatic | 建帧，`locals[0]` 为首个参数；调用前保证目标类已初始化 |
| `0xba` | invokedynamic | 首次执行时链接（读 `BootstrapMethods` → 引导方法句柄 → 建调用点并缓存），目前支持 `StringConcatFactory.makeConcatWithConstants` / `makeConcat` |

参数按描述符 `(...)` 倒序弹栈填入 `locals`。`invokevirtual` 命中 static 方法时报错，与 JVM 的校验行为一致。
入口方法（`main`）的数组参数按「空数组」初始化而不是 null——与 `java` 一致：`args` 恒非 null，只是长度为 0，因此 `args.length` 合法。

### 动态调用（invokedynamic）

`0xba` 后面的两个字节按 JVMS 必须为 0，读到非 0 直接报错。相关常量池项解析链是：

```
CONSTANT_InvokeDynamic → bootstrap_method_attr_index → BootstrapMethods[i]
   → CONSTANT_MethodHandle(kind=6 REF_invokeStatic) → CONSTANT_MethodRef → 引导方法
   → 参数列表（javac 用第 0 个 String 参数承载 recipe）
```

链接结果按**常量池下标**缓存在 `LoadedClass.call_sites`，与 HotSpot 的 `ConstantPoolCacheEntry` 等价：引导方法只跑一次，之后每次执行都是直接调用目标；链接失败也缓存，不重复报同一份错误。

`makeConcatWithConstants` 的 recipe 按 JDK 规范解释：`\u0001` 占位一个动态参数（按描述符类型转成文本，`int` 用十进制、`boolean` 用 `true`/`false`、引用为 null 时输出 `null`），`\u0002` 占位 `BootstrapMethods` 里的静态常量。recipe 的占位符个数必须与调用点描述符的参数个数、静态常量个数分别相等，否则在链接期报错——与 JDK 抛 `StringConcatException` 的时机一致。

`LambdaMetafactory` 会明确报「not implemented yet」：那需要接口、虚分派与捕获变量，是独立的下一层。

---

## 二、未实现

按「读 javac 产物还缺什么」到「语言能力扩展」排序。

### T2 语言能力扩展

| Opcode | 助记符 | 缺失后果 |
|--------|--------|----------|
| `0xaa`、`0xab` | tableswitch / lookupswitch | 没有 `switch` |
| `0xc0`、`0xc1` | checkcast / instanceof | 没有向下转型与类型判断 |
| `0xc6`、`0xc7` | ifnull / ifnonnull | 引用判空只能靠 `if_acmp*`（也未实现） |
| `0xa5`、`0xa6` | if_acmpeq / if_acmpne | 没有引用相等比较 |
| `0xbf` | athrow | 没有异常抛出（还需异常表与栈展开） |
| `0xb9` | invokeinterface | 没有接口调用 |
| `0xc5` | multianewarray | 没有多维数组 |
| `0x33`–`0x35`、`0x54`–`0x56` | baload/caload/saload、bastore/castore/sastore | 没有 byte/char/short 数组 |

### T3 其它（暂时不影响本课程用例）

| 范围 | 说明 |
|------|------|
| `long` / `float` / `double` 全家族 | `0x09`–`0x0f`、`0x14`、`0x16`–`0x18`、`0x1e`–`0x29`、`0x2f`–`0x31`、`0x37`–`0x39`、`0x3f`–`0x4a`、`0x50`–`0x52`、`0x61`–`0x63`、`0x65`–`0x67`、`0x69`–`0x6b`、`0x6d`–`0x6f`、`0x71`–`0x73`、`0x75`–`0x83`、`0x85`–`0x98`、`0xad`–`0xaf`（lreturn / freturn / dreturn） |
| `0xc4` | wide：超过 255 的局部变量槽 |
| `0xc2`、`0xc3` | monitorenter / monitorexit：synchronized |
| `0xc8`、`0xc9` | goto_w / jsr_w：超长跳转 |
| `0xa8`、`0xa9` | jsr / ret：已废弃的子程序跳转 |

---

## 三、与 JVM 的语义差异

1. **没有异常机制。** 所有运行时错误（越界、null、除零、类型不符）都是 `fprintf(stderr, ...)` 后终止进程，没有 `exception_table`、`athrow` 与栈展开。
2. **没有虚分派。** 类层次（`extends`、父链字段布局、沿父链的方法解析）已经建立，但 `invokevirtual` 仍按常量池 owner 静态选实现，没有 vtable/itable：父类引用指向子类对象且子类覆写时，调到的还是父类实现。
3. **只有单字值。** `Value` 是 `int` / `ref` / `null` 的 tagged union，没有 `long`、`float`、`double`，也没有类别 2 的槽位占位规则。
4. **没有类加载的链接阶段。** `loader.c` 完成读取、解析与 `<clinit>` 初始化，但没有独立的验证 / 准备 / 解析三步，也没有双亲委派（`java/*` 一律拒绝从磁盘加载）。
5. **没有 GC。** `HEAP_CAP` 固定，进程退出时统一释放，不做可达性分析。

## 四、运行时限制

| 项 | 值 | 说明 |
|----|----|------|
| `STACK_CAP` | 256 | 每帧操作数栈上限，溢出报错 |
| `LOCALS_CAP` | 256 | 每帧局部变量槽上限 |
| `FRAME_CAP` | 64 | 调用深度上限 |
| `HEAP_CAP` | 512 | 堆对象上限（含字符串与数组） |

这几个上限对应 JVMS 里 `max_stack` / `max_locals` 的「已声明但未使用」状态：`StackMapTable` 已有，但 VM 仍按固定容量分配，没有按方法声明的上限动态建帧。

## 五、核对方式

表的行数应与 VM 的 `case` 分支数一致：

```sh
grep -o 'case 0x[0-9a-f][0-9a-f]' src/vm/vm.c | sort -u | wc -l    # 80
```

新增指令时同时改四处：`vm.c`（执行）、`csgp.c`（反汇编）、`classfile/stackmap.c`（帧推导，仅当 csgc 会产出该指令）、本文件。
