# csgv 字节码指令参考

对应 `src/vm/vm.c` 中 `execute` 已实现的 opcode。逐条补齐即可。

---

## 目录

| Opcode | 助记符 | 状态 |
|--------|--------|------|
| `0x00` | nop | 待补 |
| `0x02` | iconst_m1 | 待补 |
| `0x03`–`0x08` | iconst_0 … iconst_5 | 待补 |
| `0x10` | bipush | 待补 |
| `0x11` | sipush | 待补 |
| `0x12` | ldc | 已写 |
| `0x15` | iload | 待补 |
| `0x19` | aload | 待补 |
| `0x1a`–`0x1d` | iload_0 … iload_3 | 待补 |
| `0x2a`–`0x2d` | aload_0 … aload_3 | 待补 |
| `0x2e` | iaload | 待补 |
| `0x32` | aaload | 待补 |
| `0x36` | istore | 待补 |
| `0x3a` | astore | 待补 |
| `0x3b`–`0x3e` | istore_0 … istore_3 | 待补 |
| `0x4b`–`0x4e` | astore_0 … astore_3 | 待补 |
| `0x4f` | iastore | 待补 |
| `0x53` | aastore | 待补 |
| `0x60` | iadd | 待补 |
| `0x64` | isub | 待补 |
| `0x68` | imul | 待补 |
| `0x6c` | idiv | 待补 |
| `0x70` | irem | 待补 |
| `0x74` | ineg | 待补 |
| `0x99` | ifeq | 待补 |
| `0x9a` | ifne | 待补 |
| `0x9f` | if_icmpeq | 待补 |
| `0xa0` | if_icmpne | 待补 |
| `0xa1` | if_icmplt | 待补 |
| `0xa2` | if_icmpge | 待补 |
| `0xa3` | if_icmpgt | 待补 |
| `0xa4` | if_icmple | 待补 |
| `0xa7` | goto | 待补 |
| `0xb1` | return | 已写 |
| `0x57` | pop | 待补 |
| `0x59` | dup | 待补 |
| `0xb2` | getstatic | 已写 |
| `0xb3` | putstatic | 已写 |
| `0xb4` | getfield | 已写 |
| `0xb5` | putfield | 已写 |
| `0xbb` | new | 已写 |
| `0xb6` | invokevirtual | 已写 |
| `0xb7` | invokespecial | 已写 |
| `0xb8` | invokestatic | 待补 |
| `0xac` | ireturn | 待补 |
| `0xbc` | newarray | 待补 |
| `0xbd` | anewarray | 待补 |
| `0xbe` | arraylength | 待补 |

---

## ldc

- Opcode：`0x12`
- 助记符：`ldc`
- 操作数：`u1` 常量池下标
- 作用：从常量池加载常量并压栈
- 与 JVM 区别：仅支持 Integer、String；不支持 float / Class / MethodType 等，也无 `ldc_w` / `ldc2_w`

## return

- Opcode：`0xb1`
- 助记符：`return`
- 操作数：无
- 作用：从返回类型为 void 的方法返回（弹出当前帧）
- 与 JVM 区别：若已是入口帧则直接结束进程；无监视器退出等额外语义

## getstatic

- Opcode：`0xb2`
- 助记符：`getstatic`
- 操作数：`u2` 常量池 Fieldref 下标
- 作用：读取静态字段并压栈
- 与 JVM 区别：`System.out` 仍压占位 null；本类用户静态字段走 LoadedClass 槽位，并触发 `<clinit>`

## putstatic

- Opcode：`0xb3`
- 助记符：`putstatic`
- 操作数：`u2` 常量池 Fieldref 下标
- 作用：弹出栈顶写入静态字段
- 与 JVM 区别：仅支持本项目用户类静态字段；写入前 ensure 类初始化

## invokevirtual

- Opcode：`0xb6`
- 助记符：`invokevirtual`
- 操作数：`u2` 常量池 Methodref 下标
- 作用：调用实例方法（弹出接收者与参数，按需压入返回值）
- 与 JVM 区别：仅支持 `PrintStream.println`（int/boolean/String），直接打印到 stdout，不查虚表、不建帧

## new

- Opcode：`0xbb`
- 助记符：`new`
- 操作数：`u2` 常量池 Class 下标
- 作用：分配未初始化实例引用并压栈（调用方常接 dup + invokespecial `<init>`）
- 与 JVM 区别：仅支持已加载用户类；按声明顺序为非 static 字段分配槽并零初始化

## dup

- Opcode：`0x59`
- 助记符：`dup`
- 操作数：无
- 作用：复制栈顶一项（用于 `new` 后保留一份引用再调用构造）
- 与 JVM 区别：仅实现单字 dup；无 dup_x1 / dup2 等变体

## getfield

- Opcode：`0xb4`
- 助记符：`getfield`
- 操作数：`u2` 常量池 Fieldref 下标
- 作用：弹出对象引用，读取其实例字段并压栈
- 与 JVM 区别：仅非 static 字段；null 接收者报错

## putfield

- Opcode：`0xb5`
- 助记符：`putfield`
- 操作数：`u2` 常量池 Fieldref 下标
- 作用：弹出值与对象引用，写入实例字段
- 与 JVM 区别：仅非 static 字段；null 接收者报错

## invokespecial

- Opcode：`0xb7`
- 助记符：`invokespecial`
- 操作数：`u2` 常量池 Methodref 下标
- 作用：调用构造或 super 专用方法
- 与 JVM 区别：`Object.<init>` 仅丢弃接收者；本类 `<init>` 建帧且 `locals[0]` 为接收者
