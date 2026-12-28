# javac 与 csgc 架构对比

> 对比基线：OpenJDK javac（经典管线，与 OpenJDK 官方《Hitchhiker's Guide to javac》一致）vs 本仓 `src/compiler`（csgc）。
> csgc 侧依据：`src/compiler/*.c`、`include/*.h`、`README.md` 实读；javac 侧依据：OpenJDK 官方文档与源码结构。

## 两边的流水线概览

```
javac (OpenJDK):  Parse → Enter/MemberEnter(符号入表) → [注解处理多轮] → Attr(类型检查)
                  → Flow(定值分析) → TransTypes(泛型擦除) → Lower(内部类/枚举等脱糖)
                  → Gen+Items(AST直接→字节码) → ClassWriter
                  ★ 没有独立 IR，AST 一路变形直出到字节码

csgc (本仓):      lex → parse → names(JLS 6.5.5 名称预解析,改写AST)
                  → sema(resolve→typecheck→returns 三趟) → lower(AST→显式IR树+slot分配)
                  → codegen(IR→字节码, 经CgEnv回调表) → cf_write(+独立stackmap.c)
                  ★ 有显式 IR 层，是教科书式 "AST→IR→CodeGen" 分层
```

## 架构对比表

| # | 维度 | javac (OpenJDK) | csgc | 谁的结构更优 |
|---|------|-----------------|------|------------|
| 1 | **实现语言/内存** | Java，跑在 JVM 上，GC 管内存 | C，手工 `malloc/free` + 所有权注释（"借用/拥有"），失败路径手工清理 | javac（无内存管理负担，可专注于算法） |
| 2 | **中端 IR** | **无独立 IR**：`Gen` 用 `Items`（栈形状惰性建模）+ `Code`（栈状态机）从 AST 直出字节码 | **有显式 IR**（`IrExpr/IrStmt` 树 + slot 分配 + 描述符），`--ir` 可导出 JSON | **csgc**（javac 直出被公认为其最大结构弱点，社区多次提案加 IR 均未落地） |
| 3 | **符号/类型系统** | 完整 `Symbol/Type/Symtab/Scope` 模型：声明与使用点解耦，链式 Scope O(1) 查找，`Names` 全局驻留 | **AST 即符号表**：`AstTypeRef` = 枚举 kind + 类名字符串，类/字段/方法线性查找 | javac（量级差距最大的地方） |
| 4 | **泛型** | 源码可声明泛型：`Infer` 推断、`TransTypes` 擦除、自动 bridge | 源码**不能**声明泛型；仅消费外部 classfile 的 `Signature` 属性文本，按需特化 | javac |
| 5 | **语义分析组织** | 按关注点拆包：`Attr/Check/Resolve/Infer/Flow/Annotate` 各司其职 | 单文件 `sema.c` **21,251 行**巨石，内部三趟（resolve→typecheck→returns） | javac |
| 6 | **多文件/循环依赖** | **队列驱动延迟归因**：`Todo` 队列按需拉入符号，天然支持前向引用与增量 | `--module` 全量解析后**合并成一张大 AST** 整趟 sema（whole-program） | javac（可扩展到数千文件不爆内存；csgc 合并法在 3839 文件规模已靠进度日志硬撑） |
| 7 | **脱糖策略** | `Lower`/`LambdaToMethod` 对同一棵 AST 做 Visitor 变换（内部类、枚举、字符串 switch 等） | `lower.c` 把脱糖与"AST→IR"合为一趟（for 降糖、lambda→indy 等） | javac（关注点更细）；csgc 合趟在教学场景可接受 |
| 8 | **后端发射** | `Gen`+`Items` 惰性求值，`Code` 边发射边模拟栈，供 StackMapTable 生成 | `codegen.c` 显式静态算栈深（`cg_expr_stack`），`CgEnv` 函数指针表隔离发射接口 | 平手（csgc 的 CgEnv 抽象干净；javac 的 Items 技巧性强但难维护） |
| 9 | **classfile 写出** | `Pool`+`ClassWriter` | 独立 `classfile.c` + `stackmap.c`，且**写出后反读自检**（`--class` JSON） | csgc 微胜（自证机制 javac 反而没有公开等价物） |
| 10 | **诊断体系** | `JCDiagnostic` 结构化 + `Log` **多错误累积** + i18n 资源包 + `-Xlint` 警告分级 | `fail_at` → stderr 行/列+消息，**首个错误即中断阶段**，无恢复、无 i18n | javac |
| 11 | **可扩展/可嵌入** | `Context` 工厂注册让全子系统可替换，同进程嵌入 IDE；JSR-199 API；JSR-269 注解处理（生成代码再入管线） | CLI 单体，无插件；注解仅解析到 AST/字节码属性，不执行处理器 | javac |
| 12 | **名称解析** | 与符号表一体的 Scope 机制，JLS 6.5 完整实现 | 独立 `names.c` 一趟预解析**直接改写 AST** 成二进制名，简化版 JLS 6.5.5 | javac（但 csgc 把它单独成趟、接口注解写得极清楚，教学可读性反而好） |
| 13 | **教学可观测性** | 无公开 sidecar（藏在 `-XD` 选项里） | `--ast/--ir/--class` 三级 JSON 导出 + `csgp` 反汇编 + `csgv` 执行器，闭环齐全 | **csgc** |
| 14 | **配套语义基线** | （无此概念，是产品） | README 逐条锁定"与 javac 的有意差异"并绑定测试用例名 | **csgc**（工程态度上的亮点） |

## 结论：哪边整体设计更好

**整体架构是 javac 明显更好，而且是压倒性的**——原因集中在四点：

1. **Symbol/Type 模型**是 javac 的地基优势：声明与使用点解耦后，泛型推断、重载解析、桥方法、增量编译全都顺着这个抽象自然长出来。csgc 用"类型=枚举+字符串"支撑，导致每加一个语言特性（README 里外部泛型那一长段就是证据）都要在 `sema.c` 里贴着字符串比较打补丁，复杂度指数上升。
2. **按关注点切分的 comp 包 vs 21k 行单文件**：javac 每个 phase 是一个独立 Visitor，可单测、可替换；`sema.c` 已经大到只能靠全文搜索定位逻辑。
3. **队列驱动的延迟归因 vs 全量合并**：javac 按类粒度拉取依赖，3939 个文件和 3 个文件是同一套机制；csgc 的合并法是把整个模块摊平成一张表，靠内存硬扛，不可增量。
4. **诊断体系**：javac 能一次报出 20 个错误让你一轮修完；csgc 一错即停，每次只看到第一个。

**但 csgc 有两处设计比 javac 的对应选择更"正确"，值得在表里给它记分**：

- **显式 IR 层**（对比表 #2）：javac "AST 直出字节码"是公认的历史包袱——`Items` 的惰性栈建模精巧却难维护，也是它几乎做不了任何高层优化的根因。csgc 的 `AST → IR → codegen` 才是教科书分层，且 IR 可 JSON 导出、可独立验证。
- **自证工具链**（对比表 #9/#13）：写出后反读回 JSON 对拍、差异表绑定回归用例——这种"每个语义决策都有测试锚点"的做法，OpenJDK 反而没有这么直接的可观测面。

## 若要向 javac 借鉴，优先级排序

1. **拆分 `sema.c`**：按 Check（合法性）/ Resolve（重载适用性）/ Attr（类型推导）拆成三个文件——不需要学 javac 的 Visitor，只学它切关注点的方式，这是当前最大的维护性风险。
2. **诊断改为错误累积**：一个 `Sema.errors` 数组 + 返回时汇总打印，改动小收益大。
3. **引入驻留字符串表（interner）**：替代满地的 `strcmp`——这是通往符号表的最小中途站，不用一步到位做完整 `Symbol` 体系。

## 附：符号/类型系统改造对编译速度的实测（2026-12-26）

> 方法：合成模块缩放实验（200/400/800/1600 个类，跨类引用+继承链），`CSGC_PROGRESS` 流式打点分段计时；
> 反事实补丁 = 给模块类名加哈希集合（模拟 javac `Symtab` 的 O(1) 查找），测速后已还原。

### 缩放基线（未打补丁）

| n | full(ms) | parse(ms) | names(ms) | sema(ms) | lower/write(ms) |
|---|---------|-----------|-----------|----------|-----------------|
| 200 | 285 | 82 | — | — | — |
| 400 | 635 | 164 | 227 | 33 | ~142 |
| 800 | 1722 | 328 | 829 | 116 | ~410 |
| 1600 | 5401 | 559 | **2903** | 306 | ~1754（I/O 噪声大，1.7~3.1s 波动） |

- parse 线性；**names 解析 ≈ n^1.85（近平方）**，n=1600 时占总时间 54%；lower/write ≈ n^1.9；sema 超线性但当前合成密度下绝对值小。
- classpath 层只占 ~105ms/5400ms（≈2%），`cp_has_class` 被调 246,752 次但索引缓存命中，外部 class 重读**不是**该工作负载的瓶颈。

### 实测到的 O(n) 热点（正是符号表设计要消灭的东西）

| 位置 | 问题 | 触发频率 |
|------|------|----------|
| `names.c: module_has_class` | 对模块全部类名线性 `strcmp` | 每个类型引用探测一次 |
| `names.c: find_local_class_decl` | 对模块全部类声明线性扫描（还带 `strrchr`） | 每个未在本单元命中的名字 |
| `sema.c: class_index` | 对合并后类表线性扫描，`binary_is_subtype_named` 每次调用做两遍 | 每次子类型检查 |
| `lower.c:2954` | **每个类**把整个模块的全部类型声明深拷贝进该类 `IrProgram.type_decls`（n=1600 → 256 万次结构+字符串拷贝） | 每类一次 |

### 反事实实验（加哈希后）

| n | names 前(ms) | names 后(ms) | 加速 |
|---|--------------|--------------|------|
| 400 | 227 | 25 | 9× |
| 800 | 829 | 57 | 15× |
| 1600 | **2903** | **68** | **43×** |

full best-of-3：n=1600 从 5401ms → 4139ms（下限受 lower/write 的 I/O 噪声压制）。按 n^1.85 外推到 spring-boot 全树规模（3839 文件），仅 names 一项就从约 16s 量级压到亚秒级。

### 结论

- **速度收益是真的、且随规模平方放大**——但收益来自 O(1) 查找结构本身，不来自「泛型 Type 建模」那部分。
- 也就是说：javac 设计里的「快」可以**单独摘出来**——约 40 行哈希补丁（`module_has_class` / `find_local_class_decl` / `class_index` 三处）即可拿到大头，不需要重写类型系统。
- 完整 Symbol/Type 重写的第一收益仍是架构（可维护、可扩展、可做增量），速度是副产品；`lower.c` 的 `type_decls` 全量深拷贝则确实要靠「共享符号表」这类结构才能优雅修掉。

## 附二：Symbol/Symtab 重写实施记录（2026-12-26）

> 按上节结论完成完整落地：新增 `include/sym.h` + `src/compiler/sym.c`（对标 javac `code.Names` / `code.Symbol` / `code.Symtab` / `comp.Enter`），全链路接线，`make test` 338/0 全绿 + P1 冒烟 PASS。

### 新模块（sym.h / sym.c）

| 组件 | 对标 javac | 说明 |
|------|-----------|------|
| `sym_name()` / `sym_name_eq()` | `util.Names` | 全局驻留名池：同一文本一份副本，比较退化为指针比较 |
| `SymClass` | `Symbol.ClassSymbol` | 类符号：二进制名（驻留）+ AST 回指针（仅名称解析期）+ 外部类解析缓存 |
| `symtab_enter_module()` | `comp.Enter` | 模块类入表；Enter 时顺带建立包前缀集合 |
| `symtab_external()` / `symtab_external_cf()` | lazy completion | 外部类**至多读盘+解析一次**，负结果也缓存；`cf` 为 Symtab 拥有的借用 |
| `sym_index_*` | — | 通用 name→int 开放寻址哈希，sema 类表索引 O(1) 化的载体 |
| 生命周期 | `Context` | `symtab_reset()` 于每次编译入口全量清空；`symtab_clear_module()` 于名称解析后撤模块条目（AST 合并使回指针失效） |

### 接线点

| 位置 | 改造 | 等价性保障 |
|------|------|-----------|
| `compiler.c` | 编译入口 `symtab_reset()`；`mod_names/mod_decls` 对齐入表（Enter）；headers 循环后 `names_set_module_binary_phase()` | Enter 顺序与 mod_names 构建同循环，下标对齐 |
| `names.c` | `module_has_class`/`module_has_package` → Symtab O(1)；`find_local_class_decl` 二进制名阶段 O(1) 快路径（精确名+简单段两探针取小下标），头部解析期保留原线性扫描 | 探测名恒为二进制名；「先声明者优先」用 `ast_index` 复刻；类名唯一由建表查重保证 |
| `sema.c` | `class_index` → `sym_index` 哈希（sema 期类名不变）；`classpath_super_name`/`classpath_is_interface` → Symtab 懒加载缓存；全部 15 处外部 class 读取-解析站点（子类型接口图、外部方法/字段选择、SAM 形状、泛型 Signature 推断、桥方法合成、注解元数据、枚举序号）→ `symtab_external_cf`，删除 `ext_read_class` 助手 | 各站点保持返回值语义（含 `classpath_is_interface` 的 -1/0/1 三态）；hit 的字符串照旧立即 `dup_text` 自有 |
| `sema.c` | `sema_intern` → `sym_name`（真驻留，去重+免逐次 malloc）；原 scratch 移交机制退化为空操作保留 | 已审计全部 65 个赋值目标：均为借用语义字段（`AstTypeRef.cls/.sig`、`generic_sig`、`erased_desc`）或立即 dup 的局部，无一处逐元素 free 驻留指针 |
| `lower.c` + `ir.c` + `compiler.c` | `type_decls` 改共享类型表：整模块构建一次（`lower_build_type_table`），各类 `IrProgram` 借用（`type_decls_borrowed` 标志，`ir_free` 跳过） | 单文件路径同样走共享表；未设共享表时回退原自建行为 |

### 实测（合成模块 1600 类，3 次取最好，与附一同一夹具）

| n | 改造前 full(ms) | 改造后 full(ms) | 加速 |
|---|----------------|----------------|------|
| 200 | 285 | 320 | 持平（噪声内） |
| 400 | 635 | 544 | 1.17× |
| 800 | 1722 | 1076 | 1.6× |
| 1600 | 5401 | **2414** | **2.24×** |

分阶段（n=1600，热缓存）：parse 677ms；**names 2903→288ms（10×）**；sema 306→217ms；lower/write ~1754→~1322ms（`type_decls` 深拷贝消除，余下为 I/O）。
缩放指数从 ≈n^1.85（近平方）降到 ≈线性（每翻倍 ×1.7~2.0）。按原外推到 spring-boot 全树（3839 文件）：names 阶段从 ~16s 量级压到 ~1.5s，总时间从 ~30s 量级压到 ~10s 量级。

### 未迁移（后续阶段）

- `sema.c` 的 `AstTypeRef`（枚举 kind + 类名字符串）仍是 AST 侧类型表示——javac 里树节点持有指向 `Type` 的引用，csgc 的完整对应需要把 21k 行 sema 的类型判断迁到 `SymType`；本次以「符号/查找层」先行，类型层保持现状（收益已全数落袋，此项是纯架构工程）。
- 成员级 Scope（每类字段/方法哈希 + 继承链 scope 链）：当前字段/方法查找沿 AST 线性走，类内规模小暂不构成热点；引入它时是 `sema.c` 拆分（Check/Resolve/Attr）的一部分。
- `names.c` 的 `names_external_supers`（嵌套类型继承链上的外部父类读取）仍走 `cp_read_class` 直读——嵌套类型解析触发频率低，留待需要时接 Symtab。
