# L3：ldc（Class / MethodType / MethodHandle）+ ConstantValue 读取

日期：2026-12-14  
状态：待实现  
选择：方案 1（用户已确认范围 A）

## 目标

1. **csgv** 在 Prepare 阶段应用字段 `ConstantValue`，使 javac 产物里「只靠属性、无 putstatic」的 `static final` 可被 `getstatic` 读到。
2. **csgv** 的 `ldc` / `ldc_w` 支持常量池 tag 7 / 15 / 16（Class / MethodHandle / MethodType）。
3. **csgc** 支持 `T.class` / 基本类型 `.class`（含 `void.class`），生成 `CONSTANT_Class` + `ldc`。
4. **csgc 仍不写** `ConstantValue` 属性（已知语义差异保留）。

## 非目标

- MethodHandle / MethodType 的 `invoke` / `invokeExact` / `asType` 等。
- 完整 `java.lang.Class` / `java.lang.invoke.*` 类库与反射 API。
- 改 csgc 改为写出 ConstantValue。
- 本轮不修 `concat_num` 浮点打印差、smoke `lambda_smoke` 文件名问题。

## 架构

```
javac .class ──cf_read──► FieldInfo.constantvalue_index
                              │
                         prepare_statics ──写入 statics[]
csgc Foo.class ──codegen──► CONSTANT_Class + ldc
                              │
                         push_ldc ──► OBJ_CLASS / OBJ_METHOD_TYPE / OBJ_METHOD_HANDLE
```

## 1. ConstantValue

### classfile

- `FieldInfo` 增加 `uint16_t constantvalue_index`（0 表示无）。
- `cf_read` 解析字段属性：名称为 `ConstantValue` 时读 `u2` 存入该字段；其它属性继续跳过。
- csgp（可选增强）：字段列表打印 `ConstantValue=#n`，便于排障。

### 应用时机（csgv）

- 在 `prepare_statics` 分配默认值之后、返回之前，对每个 `ACC_STATIC` 且 `constantvalue_index != 0` 的字段：
  - 按字段描述符从 CP 取值写入对应静态槽；
  - 支持：`I/Z/B/C/S`（Integer）、`J`（Long）、`F`（Float）、`D`（Double）、`Ljava/lang/String;`（String）。
  - 描述符与 CP tag 不匹配 → 报错并失败加载/准备。
- 不修改 Initialize / `<clinit>` 逻辑；若 javac 仍生成 putstatic，后写覆盖前值，行为可接受。

### 与差异表关系

- README「csgc 不写 ConstantValue」保留。
- 「csgv 亦不依赖」改为：「csgv 在 Prepare 读取并应用；csgc 产物仍走 `<clinit>`」。

## 2. ldc Class / MethodType / MethodHandle

### 堆对象（vm.c）

| ObjKind | 载荷 | intern 键 |
|---------|------|-----------|
| `OBJ_CLASS` | 二进制名（Utf8 拷贝或常驻指针） | 按名去重 |
| `OBJ_METHOD_TYPE` | 方法描述符字符串 | 按描述符去重 |
| `OBJ_METHOD_HANDLE` | `ref_kind` + 目标类名/方法名/描述符（解析 CP 快照） | 可不做全局去重；每次 ldc 可新对象或按 (kind,类,名,desc) 去重 |

均为引用类型，栈上 `VAL_REF`。

### push_ldc

- tag 3/4/8：保持现状。
- tag 7：解析 Class 名（含数组内部名如 `[I`、`[[Ljava/lang/String;`）→ `OBJ_CLASS`。
- tag 16：Utf8 描述符 → `OBJ_METHOD_TYPE`。
- tag 15：`cf_method_handle` + 解析 Fieldref/Methodref/InterfaceMethodref → `OBJ_METHOD_HANDLE`；解析失败报错。
- 其它 tag：仍 unsupported。

### 可观测性

- `System.out.println`：  
  - Class → 打印二进制名（与内部名一致，如 `Foo`、`[I`）；  
  - MethodType → 打印描述符；  
  - MethodHandle → 打印 `kind=N Class.name:desc` 一类单行摘要。
- **不**实现 `getName` 等虚方法（除非现有分派已能走到；本轮不新增 Class 方法表）。

### stackmap（csgc）

- 若 csgc 产出 `ldc` Class：按引用类型入栈（与 String 同类处理即可）。
- MethodType/MethodHandle：本轮 csgc 不主动产出这两种 ldc，stackmap 遇 javac 路径不强制；若推导碰到 tag 15/16，按引用处理以免崩。

## 3. csgc：类字面量

- 语法：主键名 / `Object` / `String` / 基本类型 / `void` 的 `.class`；以及已有类型语法可写出的数组形式（如 `int[].class`、`String[][].class`）。
- 不做：泛型擦除相关的 `List.class` 之外的参数化类型（本项目无 generics）。
- IR：类字面量表达式 → codegen 保证 `CONSTANT_Class` + `ldc`/`ldc_w`。
- 基本类型与 void 的内部名与 javac 一致：`I J F D Z B C S V`。

## 4. 测试

| 用例 | 方式 | 断言 |
|------|------|------|
| ConstantValue 静态 int/long/String | javac → csgv（smoke 或 cases 旁路） | `getstatic` 打印期望值 |
| `Foo.class` / `int.class` | csgc → csgv；csgc → `java -Xverify:all` | println 名为 `Foo` / `I` |
| MethodType / MethodHandle ldc | 小段 javac 源（或固定 `.class`）→ csgv | 能加载执行且 println 摘要稳定 |
| 回归 | `make test` + `make smoke` | 全绿；csgc 产物仍无 ConstantValue |

负向（可选）：ConstantValue 类型与字段描述符不匹配 → csgv 明确报错。

## 5. 文档同步

- `docs/opcodes.md`：`ldc` 行扩展支持的 CP 类型；语义差异第 6 条改写。
- `README.md`：已知差异表 ConstantValue 行；L3 第 2 条标完成。

## 验收标准

1. javac 带 ConstantValue 的 `static final` 在 csgv 上 `getstatic` 正确（不依赖 `<clinit>` putstatic）。
2. csgc 编译的 `X.class` / `int.class` 经 HotSpot `-Xverify:all` 可运行。
3. csgv 对 MethodType/MethodHandle 的 `ldc` 不报 `unsupported ldc`，stdout 可断言。
4. 现有 `diff_clinit_const` / ConstantValue smoke 契约不回退（csgc 仍不写该属性）。
