# Spring Boot 3.0.13 × csgc × Java 17：倒推实施规划

> 规划日期：2026-12-17
> 目标代码：`java/spring-boot-3.0.13`（tag `v3.0.13`，已下载到本地并被 `.gitignore` 忽略）
> 现状基线：`make test` / `tests/test.ps1 -Jdk` 全绿（csgv 侧教学 JVM 不变）

---

## 0. 终点定义

**目标句**：用 `csgc` 把 Spring Boot 3.0.13 的**主源码**编译成 Java 17 class 文件，由**真实 HotSpot Java 17** 加载运行，并最终启动一个 Spring Boot 应用。

先把边界说清楚，避免目标漂移：

| 项 | 决定 | 理由 |
|----|------|------|
| 编译对象（主目标） | 4 个核心模块 `src/main/java`：**2171 文件 / 203,245 行** | 跑起一个 Spring Boot 应用的最小闭环 |
| 编译对象（后续） | 其余主模块（devtools / test 等 1260 文件）、测试源码（2329 文件） | 加分项，不是终点必需 |
| 排除 | `spring-boot-docs`（357 主文件，其中 323 个是 Kotlin）、`spring-boot-tools` 的 Gradle 插件/CLI | docs 需要 Kotlin 编译器；tools 依赖 Gradle API，与“csgc 编译 Java 源码”无关 |
| 依赖 | Spring Framework 6.0.14、Jakarta、Tomcat、Jackson、Micrometer 等**直接用官方二进制 jar** | 本目标是编译 Spring Boot 自身；依赖用 javac 官方产物是正确定位（如要自举可作远期延伸） |
| 注解处理器 | 先跳过（按 `-proc:none` 处理） | `spring-boot-configuration-processor` 只产出 IDE 用的 metadata JSON；缺失最多损失自动配置元数据的补全提示，不影响启动 |
| 运行期 | **HotSpot 17** | 用户目标明确“可以用 java17 运行”；csgv 缺真实 JDK 类库/GC，把 Spring 跑在 csgv 上不属于本目标，csgv 只需保持既有回归不破 |
| 产物形态 | 包目录 class 输出 → 可选打 jar（构建脚本负责资源和 jar，不属 csgc 职责） | 与 javac + Gradle 的分工一致 |

### 验收阶梯（由低到高，逐级锁定）

| 级别 | 内容 | 怎么算通过 |
|------|------|-----------|
| **R0** | 全部编译产物可被 HotSpot 17 **加载 + 校验** | `java -Xverify:all` 加载所有生成类；反射冒烟（类/字段/方法/泛型签名/注解数量与 javac 产物一致） |
| **R1** | 最小非 Web 应用启动 | `SpringApplication.run(...)` 打出 banner / Started 日志，上下文正常关闭，退出码 0 |
| **R2** | 自动配置与绑定 | `@SpringBootApplication` 自动配置、`@ConfigurationProperties` 绑定、条件注解、profile、事件/监听器 |
| **R3** | Web 应用 | `spring-boot-starter-web` + 内嵌 Tomcat 启动，`@RestController` 响应 HTTP 请求 |
| **R4** | 全量主源码（含 actuator 等） | 所有核心模块 2171 文件编译通过并验证；tests / 其余模块作延伸 |

---

## 1. 倒推链：终点成立需要什么

```
目标 G：csgc 编译 SB 3.0.13 源码，Java 17 可运行
├─ G1 语言面：csgc 能接受 SB 用到的全部 Java 17 语法（语法 + 语义）
├─ G2 外部世界：能解析 JDK 17 类库 + Spring Framework 6.0.14 等依赖 jar 里的类型/成员/泛型签名
├─ G3 产物保真：class v61 的字节码、属性、桥方法、StackMap 满足
│              HotSpot 校验器 + Spring 的 ASM/反射读取
├─ G4 工程构建：模块级多文件编译、包目录布局、资源文件、依赖 classpath
└─ G5 运行闭环：真实依赖 jar + 我们编译的 spring-boot jar 在 java17 上启动成功
```

`csgc` 现在能做到的是：**单文件编译 + 目录 classpath + 教学 rt 引导类 + 已支持大量语言特性（lambda/方法引用、异常、泛型消费侧、StackMap、TWR 等）**。
离 G1–G5 的差距集中在五块：①工程与类路径基座 ②语法覆盖 ③语义/类型系统（泛型、注解、嵌套类、真实枚举） ④class 文件属性保真 ⑤运行验收。下面逐块量化。

---

## 2. 差距盘点（全部有数据支撑）

### 2.1 目标规模

| 模块 | main 文件数 | test 文件数 | 备注 |
|------|------------:|------------:|------|
| spring-boot | 702 | 459 | 核心，依赖 spring-core/context |
| spring-boot-autoconfigure | 691 | 465 | 依赖 spring-boot |
| spring-boot-actuator | 378 | 208 | 依赖 spring-boot |
| spring-boot-actuator-autoconfigure | 400 | 302 | 依赖 actuator + autoconfigure |
| **核心 4 模块合计** | **2171（203,245 行）** | 1434 | |
| devtools / test / test-autoconfigure | 362 | 486 | 后续可选 |
| spring-boot-tools | 541 | 394 | Gradle 插件/CLI，排除 |
| spring-boot-docs | 357 | 15 | 含 323 个 Kotlin 主文件，排除 |
| **全项目 main 合计** | **3431（302,841 行）** | 2329 | |

其他事实：

- 核心 4 模块主源码 import 了 **526 个**外部顶层包根（`org.springframework.*`、`jakarta.*`、`io.micrometer.*`、`com.fasterxml.jackson.*`、`org.apache.*`…）；整个 `spring-boot-project` 各 `build.gradle` 共声明 **681 条**外部依赖（大量是 optional）。编译 classpath 必须由 Gradle 解析后整体提供，不能只手挑几个 jar。
- 主源码资源文件 **83 个**（其中 61 个在 `META-INF/`：`spring.factories`、`AutoConfiguration.imports`、附加元数据 JSON 等），打包/运行必须原样带上。
- JDK 基线 17，class 文件版本必须 **61**。

### 2.2 特性 × 现状矩阵（核心 4 模块 main 2171 文件中命中文件数）

| 特性 | 命中文件 | csgc 现状 | 主要缺口 |
|------|---------:|-----------|----------|
| 注解使用 `@Xxx` | **1522（70%）** | ❌ 完全不支持（lexer/parser 都不过） | 语法、注解类型解析、常量求值、回写属性 |
| 注解类型声明 `@interface` | 80 | ❌ | ACC_ANNOTATION、AnnotationDefault、元注解 |
| 成员/嵌套类、内部类 | **478（22%）** | ❌（README 明确后置） | 嵌套类型符号表、`Outer$Inner`、`this$0`、NestHost/NestMembers |
| 匿名类 | 52 | ❌ | `Outer$1`、EnclosingMethod、捕获外层局部变量 |
| lambda / 方法引用 | 407 / 372 | ✅ 已有（部分限制） | 需与泛型/嵌套类/重载互操作 |
| 泛型**声明**（类/接口 82，方法 96） | ~8% 文件声明；**使用几乎每文件** | ⚠️ 仅支持**消费**外部 jar 的 Signature 与局部实参替换 | 类型变量、上界、捕获转换、推断（diamond/目标类型/lambda）、擦除、桥方法 |
| enum 声明 | 92 | ⚠️ “半步”：自包含类，**不是** `java.lang.Enum` | 真实 Enum 模型、`values/valueOf`、常量体、枚举 switch |
| `instanceof` 模式绑定 | **164（7%）** | ❌ | 语法、流作用域、降级 |
| switch 表达式 / `yield` | 2（主源码全量 19 个文件含箭头 switch 写法） | ❌ | 解析、降级、穷尽性（教学放宽） |
| record | 2 | ❌ | 解析、组件、规范/紧凑构造器、Record 属性 |
| sealed / permits | 1 | ❌ | 解析、PermittedSubclasses |
| 文本块 `"""` | 主源码 0（全项目 10） | ❌ | 低优先，顺手补 |
| `var` | **0** | ❌ | 无需为此排期 |
| `import static` | 核心 3（全项目 1822，多在测试） | ❌ 显式报 `static import is not supported` | 成员/按需静态导入、嵌套类型导入 |
| TWR / multi-catch / synchronized / assert / throws | — | ✅ 已完成 | 不占排期 |
| 读 jar / JDK 17 平台类 | — | ❌ `-cp` 只读目录；引导类用教学 rt 桩 | zip/jmod 读取、JDK17 平台模式、CP tag 15–20、未知属性容错 |
| 多文件模块级编译 | — | ❌ 每次只收 1 个源文件；`-d` 需核对包目录布局 | 批量编译、共享符号表、`-parameters`、UTF-8 |
| 属性产出 | — | 仅有 Code/StackMap/Exceptions/BootstrapMethods 等基础 | Signature、Runtime*Annotations、InnerClasses、EnclosingMethod、NestHost/Members、Record、PermittedSubclasses、MethodParameters |

**探针实测**（当前 `csgc` 直接编译真实文件就在语法层失败）：

```
SpringApplication.java:188:91: error: expected ';'
ApplicationPid.java:38:65: error: expected expression
```

### 2.3 架构层面的两个硬约束（不只是“补语法”）

1. **多文件编译单元**：Spring Boot 一个模块内类与类互相引用且成环，不能逐文件靠 classpath 猜。需要“一个模块一次编译、多个 AST 共享一张符号表”，再按类逐个 lower/写 class（正是 `compiler.c` 现在对单文件多顶层类的做法扩展到“多文件”）。
2. **语义类型表示**：现在 `AstTypeRef` 以字符串/局部替换为主，撑不起“类型变量 + 替换 + 捕获 + 推断 + 擦除 + 桥方法”。需要引入正式的类型表示（或等价的类型上下文），否则泛型会和注解/嵌套类/重载纠缠成不可维护的补丁堆。**这一项必须在 P2 开头做，不能边写边凑。**

---

## 3. 分阶段路线（倒推序，每阶段有可测出口）

总原则：先建**基座与度量**（否则不知道往哪打），再**语法全覆盖**（最容易验证的里程碑），然后攻克**语义三座山**（泛型、注解、嵌套类/枚举，按频率切片），**类文件保真**与语义切片并行交付，最后**整模块编译 → 运行验收**。

> 切片顺序由数据决定：每做完一块就重跑全量扫描，看剩余 blocker 排行再决定下一个切片。

### P0 基座与度量（先做，否则后面全是盲打）

| 任务 | 内容 | 交付 | 状态 |
|------|------|------|------|
| P0.1 依赖基线 | 用仓库自带 `gradlew`（或脚本解析 `build.gradle`）输出 4 核心模块的 `compileClasspath` jar 坐标并缓存到 `build/deps`（不入库）；核对是否全部为纯 Java、无生成源码依赖 | `deps.txt` + jar 清单 | ✅ 493 个唯一 jar，`scripts/p0-deps.ps1` |
| P0.2 JDK 17 平台类 | 按“只扫描用到的 JDK 类”方案生成编译期裁剪视图 `build/deps/jdk17-used`（仅平台元数据，不进教学 `rt`/产物），同时支持直接读 `jmods` | 两种模式切换，老测试不动 | ✅ `--platform jdk17|目录`，4648 个闭包类 |
| P0.3 classpath 与 reader | `-cp` 支持目录/jar/zip/jmod（inflate）；class 读取器容忍 CP tag 15–20、未知属性、解析 Signature/InnerClasses/Record/Nest 等；惰性缓存类元数据 | 冒烟：csgc 编译一个引用 `java.util.List` + `org.springframework.util.StringUtils` 的小类，产物在 java17 上跑通 | ✅ `classpath.c`，`scripts/p0-smoke.ps1` |
| P0.4 批编译驱动 | `csgc --module <srcroot> -d <out> -cp ...`：多源文件共享符号表、按包写目录、UTF-8、`-parameters`（产出 MethodParameters）；核对 `-d` 的包目录布局 | 单个模块可一条命令编译 | ✅ 循环跨包/包目录/`--parameters` 冒烟通过 |
| P0.5 度量 harness | 脚本逐文件跑解析/编译，错误按类别聚合（语法未支持 / 未解析类型 / 未实现语义 / 代码生成失败），产出 `build/reports/sb-baseline.md` | 首份 blocker 排行（作为后续排期依据） | ✅ 2170 文件，452 通过 / 1718 失败（20.83%） |

**出口**：P0.3/P0.4 冒烟通过（`scripts/p0-smoke.ps1` 全 PASS）；基线报告给出实际 2170 文件的可解析率、各类错误 Top-20（见 `build/reports/sb-baseline.md`）。P0 当前未做内置“缺类自动回退 jmods 重算闭包”的自动闭环：裁剪视图由 `scripts/p0-jdk-scan.py` 做传递闭包静态生成，需要新增 JDK 依赖时重跑该脚本；`--platform jdk17`/jmods 目录仍可直接作为完整兜底。

### P1 语法全覆盖（只到 AST，不涉类型）

实现并让**全量 2171（乃至 3431）文件 parse 通过**：

1. `import static`（单成员 / 按需 / 嵌套类型）——最小，先做。
2. 注解：声明 `@interface`（成员、默认值、数组、嵌套注解、常量、类字面量、枚举常量）、使用（类型/字段/方法/构造器/参数/局部变量/类型注解位置）、可重复注解的语法形态。
3. 类型成员嵌套：成员类/接口/enum/record 声明、静态与内部类、局部类、匿名类表达式 `new X(...) { ... }`、限定形式 `Outer.this`、`outer.new Inner()`、`A.super.m()`。
4. 真实 enum 语法：常量实参、常量类体、构造器、`switch (e)`。
5. `instanceof` 模式绑定（语法 + AST 节点）。
6. switch 表达式、箭头形式 switch、`yield`。
7. record（组件、紧凑构造器）、sealed/`permits`、文本块 `"""`。

**出口**：`--parse-only` 全量扫描 **2171/2171（核心 4 模块）、3431/3431（全部 main）通过**；AST 节点能完整表示上述结构（`--ast` 抽查）。

**P1 状态（已完成，只到语法/AST，语义留 P2）**：
- 解析结果：核心 4 模块 **2170/2170（100%）**；当前快照 `spring-boot-project` 全部 `src/main/java` **3430/3430**（原计划口径 3431 少 1 个文件）；若把 `spring-boot-tests` / `buildSrc` 等全树 `src/main/java` 计入为 **3839/3839**。
- 语法覆盖：`import static`；`@interface` 声明与各位置注解；嵌套/局部/匿名类和 `outer.new Inner()`、`I.super.m()`；enum 常量实参/类体与 switch；`instanceof` 模式绑定；switch 表达式/箭头 case/`yield`；record/紧凑构造器、sealed/`permits`、文本块；数组初始化器、内嵌赋值表达式、`Type<?>[]::new` 方法引用等。
- AST：`AstExpr` 新增 `AST_EX_ARRAY_INIT` / `AST_EX_SWITCH` / `AST_EX_ASSIGN`，`AstStmt` 新增 `AST_ST_YIELD` / `AST_ST_FOREACH` / `AST_ST_LOCAL_CLASS`；`AstClass`/`AstMethod`/`AstField`/`AstParam`/`AstImport`/`AstSwitchCase` 增加对应 P1 字段；`--parse-only --ast -o <out.json>` 可导出并抽查；`make test-p1` 冒烟通过。
- 语义/降级：新节点在 `lower.c` 显式报 `P1 ... not yet lowered`，`sema` 仍按旧子集处理，按计划留给 P2.1–P2.6；`make test` 回归（含 smoke、P1 AST smoke）全部通过，`make clean && make` 零告警。

### P2 语义与类型系统（最大工作量，按频率+依赖切片）

| 切片 | 内容 | 依赖 | 说明 |
|------|------|------|------|
| P2.1 符号表与嵌套类型 | 类型成员符号表、二进制名 `Outer$Inner`、静态导入/继承嵌套类型、访问控制 | P1 | 先于泛型与注解（它们都要挂在类型/成员上） |
| P2.2 注解语义 | 解析注解类型、求值元素（常量、类字面量、枚举、嵌套注解、数组）、retention 分类、repeatable 展开 | P2.1 | 与 P3 的属性写出同步交付 |
| P2.3 真实枚举 | `extends java.lang.Enum`、常量字段 + `<clinit>`、`values()/valueOf`、`ordinal/name` 走真实 JDK、枚举 switch 降级、常量体匿名子类 | P2.1 | 必须与真实 JDK 的 Enum 互操作 |
| P2.4 泛型（**最大山**） | ①类型变量/上界/多边界与使用时替换（类、接口、方法、构造器）→ ②擦除与描述符、调用点/字段读取补 `checkcast` → ③桥方法（擦除后签名一致但泛型不同时生成 `ACC_BRIDGE|ACC_SYNTHETIC`）→ ④推断（diamond、目标类型、泛型方法实参、lambda/方法引用实参）→ ⑤通配符/捕获转换/泛型数组边界 | 新类型表示层 | 先做**显式类型实参**的完整替换，再叠推断；与已有“外部 jar 泛型签名替换”统一到同一套类型上下文 |
| P2.5 内部类/匿名类语义 | `this$0` 合成字段与构造器参数、外层私有访问（按 Java 17 **nestmates**：`NestHost`/`NestMembers`，不生成 access$ 桥）、匿名/局部类命名与 `EnclosingMethod`、外层的 `this`/`super`、限定 `new`、捕获 effectively-final 局部变量 | P2.1 | target 61 用 nestmates 最省事且与 javac 17 一致 |
| P2.6 新模式语义 | 模式 `instanceof` 流作用域（negative 分支后的提升）、switch 表达式降级 + `yield`、record 规范/紧凑构造器与访问器、sealed 检查 + `PermittedSubclasses` | P1 | 出现少，但 core 模块确实用到 |
| P2.7 与既有能力对齐 | lambda / 方法引用 / 重载解析 / varargs / 三元在泛型+嵌套类环境下的修正；编译期常量扩展到 String/枚举/类字面量（注解值用） | P2.4 | 回归老用例不能破 |

**出口**：试点包（建议 `org.springframework.boot.origin`，10 文件，先易）→ `org.springframework.boot.system`（6）→ 逐步扩大 → **`spring-boot` 模块 702 文件 0 错误**；每个切片都配“javac 17 编译同源码 → 两者在 java17 上输出一致”的差分用例。

### P3 类文件保真（与 P2 逐切片并行）

| 属性/能力 | 用途 |
|-----------|------|
| class 版本 61、各 `ACC_*` 标志（ENUM/ANNOTATION/SYNTHETIC/BRIDGE/VARARGS/MANDATED） | HotSpot 校验 + 反射可见 |
| `Signature`（类/字段/方法/Record 组件） | **Spring 靠它做泛型注入解析**（`ResolvableType`），必须与 javac 一致 |
| `RuntimeVisible/InvisibleAnnotations`、参数注解、`AnnotationDefault`、类型注解 | Spring 用 ASM/反射读注解元数据，`@Bean`/`@Configuration` 全靠它 |
| `InnerClasses`、`EnclosingMethod`、`NestHost`/`NestMembers` | Java 17 嵌套类与私有访问 |
| `Record`、`PermittedSubclasses` | record/sealed 运行时语义 |
| `MethodParameters`（`-parameters`） | Spring 参数名发现/构造器绑定（比依赖 LocalVariableTable 更可靠） |
| `BootstrapMethods` 增补（若 record 走 `ObjectMethods`；也可让 record 生成直接方法，两种都可） | 二选一，优先直接生成方法（更少避免 verifier 风险），只要反射结果与语义对齐 |
| `wide`/`goto_w`/常量池上限、超大方法处理 | 真实代码可能出现，先扫描再决定优先级 |

**出口**：生成的全部类通过 `java -Xverify:all` 加载；特征 fixture 的 `javap -v` 与 javac 产物结构对照（属性、标志、签名一致）；反射冒烟（`getDeclaredMethods`、`getGenericSuperclass`、`getAnnotations`）与 javac 产物一致。

### P4 模块全量编译与打包

- 依赖顺序：`spring-boot`（702）→ `spring-boot-autoconfigure`（691）/ `spring-boot-actuator`（378）→ `spring-boot-actuator-autoconfigure`（400）。
- 每个模块：编译 → 拷贝 `src/main/resources`（83 文件，含 61 个 `META-INF/`）→ 可选打 jar。
- 循环：全量扫描 → 修剩余错误 → 再扫，直到核心 4 模块 **2171/2171** 编译成功且全部加载校验通过。
- 复现与度量脚本：`scripts/p4-springboot.ps1`（`make springboot`）；支持 `-Module <name>` 单模块复现，输出 `build/springboot/classes`、每模块 jar、`build/reports/sb-p4.md`、`build/reports/sb-p4-failures.txt` 与 `p4-<module>.log`。
- **出口**：`make springboot`（或脚本）一条命令产出 `build/springboot/classes` + 模块 jar；校验矩阵全绿。
- **P4 进度（2026-12-18）**：核心 4 模块已分别通过 P4 编译并产出 jar（`spring-boot` 702 / 917 classes，`spring-boot-autoconfigure` 691 / 1160 classes，`spring-boot-actuator` 378 / 487 classes，`spring-boot-actuator-autoconfigure` 400 / 468 classes），合计 2171 文件、3032 classes；jar 位于 `build\springboot\jars\`。
- **R0 校验脚本（2026-12-18 新增，2026-12-19 全绿）**：`scripts/r0-verify.ps1` 已补，使用 `java -Xverify:all` 对 `build\springboot\classes` 全量 `Class.forName` + 反射元数据读取；最新结果 `total=3032 pass=3032 fail=0`（`build\reports\r0-verify.txt`），R0 已全部通过。已清理的 9 个失败：嵌套类型 `protected/public` 的 class access_flags 补 `ACC_PUBLIC`（`AstClass.nested_public` → `IrClass.is_public`，避免影响 sema 顶层可见性判断）；嵌套接口方法引用泛型返回（`Source<T>`/`Bindable<?>`）兼容；`switch` 表达式 default 抛出分支 `max_stack` 按分支语句体取值；`Mono.zip` varargs 对已定型 poly 实参的打包判定；`foreach` 迭代数组元素补 `checkcast`。
- **回归与 P4 复验（2026-12-19）**：原 `make test` 13 个失败已全部修复（primitive cast 拒绝 Number、静态导入严格校验、接口 super 静态方法诊断、对捕获通配符实参的拦截与合法 Spring 场景放行、raw 泛型子类视图、lambda 多态返回推断、super 构造器擦除描述符等），`make test` 通过 338 / 失败 0，附加套件通过 69 / 失败 0；核心 4 模块用最新编译器全部重新编译 PASS 且无回归。

### P5 Java 17 运行验收（真正的终点）

| 级别 | 样例应用 | 验证的编译能力 |
|------|----------|----------------|
| R1 | 最小非 Web：`SpringApplicationBuilder`/`SpringApplication.run` 启动一个 `@Configuration` 类，打印 banner + `Started ...`，退出 0 | 注解、注解类型、基本泛型、lambda、嵌套类、MethodParameters |
| R2 | `@SpringBootApplication` + 自定义 `@ConfigurationProperties` + 条件 bean + 事件监听器 | 注解元数据完整性、根配置扫描、泛型解析、record/枚举（如用到） |
| R3 | `spring-boot-starter-web` + 内嵌 Tomcat + `@RestController`，curl 返回结果 | 泛型签名/桥方法/代理相关反射全部正确 |

运行方式：样例应用先用 `javac` 编译（消除变量），确认失败/成功根因在 Spring Boot 产物；全通后样例也可切 `csgc`。**出口**：R1→R2→R3 依次在 `java 17` 上通过，记录启动日志/HTTP 响应为验收证据；失败栈反推回 P2/P3 对应切片补测试。

- **P5-R1 进度（2026-12-19）**：最小非 Web 样例 `examples/r1-minimal/src/main/java/demo/R1Application.java` 与脚本 `scripts/p5-runtime.ps1 -Level R1` 已通过：`P5 R1 PASS exit=0 banner=True started=True r1ok=True`，日志见 `build/reports/p5-r1.log`（banner、`Starting R1Application`、`Started R1Application`、`R1_OK hello-r1 Marker`）。本轮修复的运行期问题：primitive array class literal 名称归一化（`byte[].class` 不再变成 `java/lang/byte[]`）；外部实例调用 owner 使用接收者静态类型（避免访问包私有 `AbstractStringBuilder` 的 `IllegalAccessError`）；接口接收者调用 `Object` 方法生成 `invokeinterface`（修复 `IncompatibleClassChangeError`）；方法引用重载数值兼容优先按 invocation 规则；补齐 `static {}` / 实例初始化块 AST→sema→lower 合并；静态泛型方法引用按 SAM 返回目标反推返回类型；`switch` 的 `case ... ->` 语句臂补 `break`（`DeferredLog` 日志贯穿修复）。另外 R1 运行脚本显式设置 `-Dorg.apache.logging.log4j.level=INFO`，避免依赖目录中的 log4j-core 默认 ERROR 级别吞掉启动 INFO 日志。
- **P5-R2 进度（2026-12-19）**：样例 `examples/r2-boot/src/main/java/demo/{R2Application,R2Properties,R2Listener,R2FeatureConfiguration}.java` + `application.properties` 与 `scripts/p5-runtime.ps1 -Level R2` 已通过：`P5 R2 PASS exit=0 banner=True started=True checks=True`，日志见 `build/reports/p5-r2.log`（`Started R2Application`、`R2_EVENT ready r2-demo:7`、`R2_OK name=r2-demo count=7 mode=FAST bean=feature-on event=r2-demo:7`）。本轮反推并修复的编译器缺陷：本地泛型方法实参的方法引用类型推断；注解数组单值简写必须编码为 `element_value` 数组；`switch` arrow 臂补 `break` 后的不可达/隐式返回误判；非泛型协变返回桥方法生成；varargs 方法引用通过合成 lambda 显式补空数组；class 文件生成 `InnerClasses` 属性（含成员类/枚举 flags，且 `abstract enum` 不再误置 `ACC_FINAL`）；接口 super 方法引用（`I.super::m`）合成本类 lambda 并以 `invokespecial` 调直接父接口、返回原始类型时保留实际目标返回类型（交由 LambdaMetafactory 装箱）；长类名泛型 Signature 描述符缓冲截断；外部 `static final String` 的 `ConstantValue` 参与注解求值（如 `@Bean(name = BeanNames.X)`）。R2 样例因 classpath 聚合了全部可选依赖，配置中关闭无关 metrics export / tracing 并排除 DataSource/R2DBC/JTA/Cassandra 自动配置，关闭上下文后显式 `System.exit(0)` 以退出非 daemon 残留线程。最终复验：`make test` 通过 338/0、附加 69/0；4 个核心模块用最新编译器全部重编 PASS（spring-boot 917 类、spring-boot-autoconfigure 1160 类、spring-boot-actuator 487 类、spring-boot-actuator-autoconfigure 468 类）；`R0 java -Xverify:all (load+reflect)` 为 `total=3032 pass=3032 fail=0`；R1、R2 均 PASS。

### P6 延伸（不阻塞终点）

- 编译核心模块的测试源码（2329 文件，需 JUnit/AssertJ/Mockito 等 classpath；全项目 1822 个文件的 static import 与 10 个文件的文本块也主要集中在这里）。
- 其余主模块：devtools、test、test-autoconfigure（362 文件），及 `spring-boot-tools` 非 Gradle 插件部分。
- 让 `csgc` 自举式编译自身产物/样例（可选）。
- csgv 侧最小同步：读取新属性不崩（执行 Spring 不在本路线）。

---

## 4. 需尽早拍板的设计决策

1. **泛型架构**：在 sema 引入正式的类型上下文（类型变量/替换/擦除/捕获），而不是继续在 `AstTypeRef` 字符串上打补丁；老的“外部 jar 泛型消费”逻辑迁移到同一套上下文，避免两套规则。
2. **嵌套类方案**：class 版本 61 + nestmates（`NestHost`/`NestMembers`），不生成 `access$xxx` 桥，与 javac 17 产物一致；读取老类时仍要能容忍合成访问器。
3. **注解处理器**：不做（不实现 `javax.annotation.processing` 运行框架）；只保留注解在 class 文件里的完整元数据。若 R2 发现缺少 `spring-autoconfigure-metadata.properties` 影响行为，再单独补最小处理器或手工生成。
4. **record 实现**：优先直接生成 `equals/hashCode/toString` 和访问器（避免 `ObjectMethods` indy 的额外引导方法）；`Record` 属性必须写，保证 `Class.isRecord()/getRecordComponents()` 正确。
5. **双模式类库**：保留现行教学 rt bootstrap 供既有 238 个用例；新增“真实 JDK17 平台”模式用于 Spring Boot 目标，避免破坏现有测试契约。
6. **编译粒度**：模块级批编译（共享符号表），模块间通过 classpath 串起来；不做全项目一次性编译（内存与时间不可控）。
7. **依赖来源**：用 Gradle 解析出的官方 jar；不试图让 csgc 编译 Spring Framework。缺失的 optional 依赖全部按 Gradle 结果补齐（526 个 import 根）。
8. **目标运行时**：只对 HotSpot 17 验收；csgv 不在关键路径，防止“顺手把 csgv 也做成能跑 Spring”导致范围爆炸。

---

## 5. 验证与度量（贯穿全程）

- **差分测试**：每个新特性先写最小源码，`javac 17` 与 `csgc` 双编译，在 `java 17` 上比对输出；关键特性加 `javap -v` 结构对照。延续现有 `test.ps1 -Jdk` 双轨思路。
- **覆盖率记分板**（每轮更新）：
  1. parse 通过文件数 / 2171（→ P1 后应 100%）
  2. sema 通过文件数（按模块）
  3. 模块全量编译通过数（P4 目标 2171/2171）
  4. 加载+校验通过类数（`java -Xverify:all`）
  5. 运行级别 R0–R3
- **真实源码回归集**：把“曾卡住我们的真实 Spring Boot 文件”固化为用例（先报错版，再修复版），避免同类 bug 回退。
- **既有门禁不变**：`make clean && make` 零告警；`make test`；`tests/test.ps1 -Jdk`；新功能不破坏 csgv 现有执行路径（纯新增属性/语法糖的产物仍保持 csgc→csgv 可用，或明确标记为 HotSpot-only 用例）。

---

## 6. 风险与对策

| 风险 | 影响 | 对策 |
|------|------|------|
| 泛型推断/捕获/桥方法复杂度高 | 可能吞掉一半以上工作量 | 严格切片：先显式实参 → diamond → 泛型方法推断 → 通配符捕获；每片配差分用例；先做数据驱动的 blocker 排行 |
| 注解保真不够（Spring 用 ASM 直接读 class 文件） | 校验通过但启动扫描发现不了 bean/注解 | P3 出口加反射 + Spring metadata 冒烟；R2 会暴露；注解值求值覆盖全部 JLS 常量种类 |
| 真实 JDK 17 class 读取（CP tag、模块） | reader 崩溃或误解析 | P0.2/P0.3 先行，用 JDK 类做读取冒烟；跳过未知属性、对 module-info 忽略 |
| 外部依赖 526 个包根、681 条声明 | classpath 缺类导致大面积“未找到符号” | 依赖由 Gradle `compileClasspath` 一次性解析；P0.1 先跑通；报告里区分“缺 jar”与“语义错误” |
| 嵌套类/内部类进入每处名字解析 | 返工面大 | P2.1 先统一符号表与二进制名；`Outer.this`、继承嵌套类型一次设计到位 |
| 大数据量编译内存/时间 | 一个模块数百文件共享符号表 | P0.4 模块批编译按文件惰性 AST、符号表共享；必要时按子包分批 |
| 64KB 方法/宽跳转等边界 | 个别类编译失败 | P4 前扫描同类问题，遇到再补 `gotow`/`wide` |
| 范围膨胀（csgv、docs、Kotlin、Gradle 插件） | 进度失控 | 本规划已显式排除；非目标清单每次评审确认 |

---

## 7. 建议的第一批动作（P0 开工清单）

1. 用 `gradlew` 对 4 个核心模块执行依赖解析，导出 jar 清单并缓存（`P0.1`）。
2. 导出 JDK17 平台类（`jimage extract` / jmods），确认 csgc 能读其中类文件（`P0.2`）。
3. 给 csgc 写错误扫描脚本，跑全量 `spring-boot-project` main 源码，产出第一份 blocker 排行（`P0.5`）——把后续排期改成数据驱动。
4. 实现 jar/zip 读取 + 平台模式冒烟，以及模块批编译骨架（`P0.3`/`P0.4`）。

四项完成后即可进入 P1（语法全覆盖），再进入 P2/P3 的切片循环。

---

## 附：与 `README.md` 整体规划的关系

本规划是 README「整体规划」在**单一具体目标**下的执行版：README 的 M5/后续项（generics 擦除、record、annotation、inner class）正是本规划 P1–P3 的主体。不同点只有一处：本目标的运行时验收显式选择 **HotSpot 17**，因此新特性的验收门禁是 `java -Xverify:all` + 运行输出，而不是 csgv 执行；csgv 的对应支持不阻塞本目标，可按既有节奏独立推进。
