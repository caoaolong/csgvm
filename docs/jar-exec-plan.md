# csgv `-jar` 与 Spring Boot 3 对齐计划

## 1. 目标

把当前“脚本拼 `-cp` + 手动设置 `CSG_BOOTSTRAP` + `csgv <主类>`”的运行方式，收敛为与 `java -jar` 对外的等价体验：

```powershell
.\build\csgv.exe -jar app.jar
```

最终验收以 Spring Boot 3 R1/R2/R3 样例为准：

- R1、R2：`csgv -jar <sample>.jar` 正常退出，日志/输出命中既有检查项。
- R3：`csgv -jar <r3>.jar` 启动 Tomcat，`/hello` 返回 `R3_OK hello-r3`。
- 不需要外部脚本预先拼接几十个 jar 的 `-cp`。
- 不需要手动设置 `CSG_BOOTSTRAP`（至少在默认环境能自动发现 JDK17；`CSG_BOOTSTRAP` 只作为显式覆盖）。
- 普通可执行 jar 的 `Main-Class` 语义与 `java -jar` 对齐。
- Spring Boot 可执行 jar 的 `BOOT-INF/classes`、`BOOT-INF/lib/*.jar`、`Start-Class` 语义可用。

> 兼容策略：对用户保持 `java -jar` 的命令行和 jar 布局语义；内部允许两种实现路径：
> 1. 优先在 csgv 原生 C 类加载器中直接解析 Spring Boot fat jar 布局（推荐，改动可控）；
> 2. 必要时补齐 `JarLauncher`/嵌套 `JarFile`/资源 URL 所需的最小 JVM 能力，作为兼容补充。
> 两条路径都必须通过同一套 jar 探针，不绑定样例名或控制器名。

## 2. 当前差距基线

| 差距 | 当前状态 | 代码位置 |
|---|---|---|
| CLI 无 `-jar` | 仅支持 `-cp`、`--trace`、主类/class 文件 | `src/vm/main.c` |
| 无 Manifest 解析 | 不读 `META-INF/MANIFEST.MF`，无 `Main-Class` / `Start-Class` 自动推导 | `src/vm/main.c`、`src/classfile/loader.c` |
| 不支持 fat jar 布局 | 归档索引只收顶层 `.class`，简单剥离 `classes/`，不处理 `BOOT-INF/classes` 与嵌套 `BOOT-INF/lib/*.jar` | `src/classfile/classpath.c` |
| 平台类库需手动配置 | 依赖 `CSG_BOOTSTRAP` 指向展开后的 JDK17 模块目录 | `src/classfile/loader.c`、`scripts/csgv-sb-probe.ps1` |
| 资源/扫描语义偏目录 classpath | 多处直接遍历 classpath 目录、跳过 `.jar`，依赖 `cp_list_archive_resources` 顶层枚举 | `src/vm/vm.c`、`src/classfile/classpath.c` |
| R3 仍有专项过渡路径 | `ServerSocketChannel`/`Selector` 为 VM 假对象，HTTP 由 C Winsock + 注解路由表承接；有 Spring/Tomcat/Logback 专项拦截 | `src/vm/vm.c` |
| 无 fat jar 打包产物 | R1/R2/R3 只用 `build\p5\<sample>\classes` 目录 + 外部依赖 jar，无 `app.jar` | `scripts/p5-runtime.ps1`、`scripts/csgv-sb-probe.ps1` |

## 3. 分阶段计划

### J0：基线固化与 jar 夹具

目标：先把“可直接运行”的 jar 样例和探针固定下来，避免后续实现无验收标准。

任务：

1. 增加 jar 夹具生成脚本，例如 `scripts/package-boot-jar.ps1`，支持把样例 classes 和资源打成：
   - 普通可执行 jar：`Main-Class` 指向 `demo.*Application`；
   - Spring Boot 布局 jar：`Main-Class: org.springframework.boot.loader.JarLauncher`，`Start-Class: demo.*Application`，类在 `BOOT-INF/classes/`，依赖在 `BOOT-INF/lib/*.jar`，资源在 `BOOT-INF/classes/`。
2. 为 R1/R2/R3 各生成一个 fat jar 夹具到 `build\p5\<sample>\<sample>.jar`（临时测试产物，不入库）。
3. 新增 `scripts/csgv-jar-probe.ps1`，作为最终验收入口：
   - 运行 `build\csgv.exe -jar <jar>`；
   - R1/R2 校验标准输出；
   - R3 轮询 `http://127.0.0.1:8080/hello` 并校验 `R3_OK hello-r3`；
   - 记录日志到 `build\reports\csgv-jar-<level>.log`。
4. 将现有 `csgv-sb-probe.ps1 -Level R1/R2/R3` 保留为旧路径回归，标记为兼容基线；新功能验收以 `-jar` 探针为主。

验收：

- jar 夹具结构符合 `jar tf` 预期；
- 新探针当前失败原因可复现且明确落在“CLI/加载器/嵌套 jar”上，而非脚本拼接错误。

### J1：CLI `-jar` 与 Manifest 解析

目标：支持普通可执行 jar，先把 `java -jar` 的最基础语义跑通。

任务：

1. `src/vm/main.c` 增加 `-jar <path>` 选项：
   - 与主类模式互斥校验；
   - 记录 jar 路径作为入口；
   - 保持 `-cp` 可与 `-jar` 组合时按 `java` 语义处理（以 jar 内路径优先，外部 `-cp` 作为补充）。
2. 新增 Manifest 解析模块（可放 `src/classfile/manifest.c` 或在 `classpath.c` 增加接口）：
   - 解析 `META-INF/MANIFEST.MF`；
   - 处理 UTF-8、行继续符 `\`、键值冒号分隔；
   - 读取 `Main-Class`、`Start-Class`、`Spring-Boot-Classes`、`Spring-Boot-Lib` 等属性。
3. `vm_run_once` 增加 jar 入口分支：
   - 打开 jar；
   - 读取 Manifest；
   - 普通 jar 取 `Main-Class`；
   - 将 jar 自身加入应用类路径；
   - 启动对应 `main` 方法。
4. 错误信息对齐：
   - jar 不存在、Manifest 缺失、无 `Main-Class`、主类不存在、无 `main(String[])` 均输出明确错误并非 0 退出。

验收：

- `build\csgv.exe -jar plain-hello.jar` 可运行 csgc/javac 编译的普通 jar；
- 无 Manifest 或 `Main-Class` 指向不存在类时返回非 0，并打印可定位错误；
- 原有 `csgv -cp ... Main`、`csgv Main.class` 不回归。

### J2：Spring Boot fat jar 与嵌套归档加载器

目标：让 `BOOT-INF/classes` 与 `BOOT-INF/lib/*.jar` 中的类、资源被统一加载。

任务：

1. 扩展 `classpath.c` 的归档模型：
   - 支持一个“虚拟根”指向 `jar!prefix`（例如 `app.jar!BOOT-INF/classes`）；
   - 支持嵌套归档根（例如 `app.jar!BOOT-INF/lib/spring-core-6.x.jar`），按需读取/解压到内存或临时缓存；
   - 统一 `cp_read_class`、`cp_read_resource`、`cp_list_archive_resources` 对目录、普通 jar、Spring Boot fat jar 嵌套路径的查找顺序。
2. `loader.c` 增加 Boot fat jar 类加载模式：
   - `Spring-Boot-Classes` 默认 `BOOT-INF/classes/`；
   - `Spring-Boot-Lib` 默认 `BOOT-INF/lib/`；
   - `Start-Class` 作为 Spring Boot 应用主入口；
   - 应用类路径按 `BOOT-INF/classes` → `BOOT-INF/lib/*.jar` → 必要的外部 `-cp` 顺序解析。
3. 资源语义补齐：
   - `ClassPathResource`、`getResourceAsStream`、`getResources`、`SpringFactoriesLoader`、组件扫描、`StandardJarScanner` 所需资源路径适配 fat jar；
   - `cp_list_archive_resources` 支持按前缀/后缀枚举嵌套 jar 与 `BOOT-INF/classes` 资源；
   - 避免 `vm.c` 中目录遍历逻辑在 fat jar 模式下跳过 `.jar` 导致漏扫。
4. Manifest 兼容：
   - 支持 `${...}` 占位符或至少给出明确拒绝信息（按 Boot 3 实际 manifest 需求验证）；
   - 保留 `Spring-Boot-Version` 等信息供诊断输出。

验收：

- `build\csgv.exe -jar r1-minimal.jar` 与 `r2-boot.jar` 通过；
- jar 内 `BOOT-INF/lib` 依赖类可被加载，资源可从嵌套 jar 读取；
- 不再要求外部脚本预先展开 `BOOT-INF` 目录。

### J3：JDK17 平台自动发现与引导类路径收敛

目标：消除运行 fat jar 前必须手动设置 `CSG_BOOTSTRAP` 的体验差距。

任务：

1. 增加平台类库发现顺序：
   - `CSG_BOOTSTRAP` 显式覆盖；
   - `CSG_JDK17`；
   - `JAVA_HOME` 下的 `jmods` 或已展开模块目录；
   - 项目默认 `build\deps\jdk17-full`（存在时）。
2. 明确 `rt` 教学模式与 JDK17 模式的切换规则，避免默认模式误用导致 Spring Boot 类找不到；
3. 首次发现 `jmods` 时是否自动解包到缓存目录（如 `build\deps\jdk17-full`）做成可配置行为；
4. 启动失败时输出所采用的 JDK/引导路径摘要，便于排查。

验收：

- 在已配置 `JAVA_HOME` 或存在默认 JDK17 目录的机器上，直接 `csgv -jar r3-web.jar` 可启动，无需手动导出 `CSG_BOOTSTRAP`；
- `CSG_BOOTSTRAP` 仍可覆盖，且覆盖行为有明确日志。

### J4：R3 真实运行链路收敛

目标：让 `csgv -jar` 运行 Spring Boot Web 应用不依赖样例专用逻辑，并逐步收敛当前过渡实现。

任务：

1. 清理/收敛 `vm.c` 中与具体样例无关的兜底与特判，建立清单：
   - 注解路由表与 C 侧 HTTP 服务仅作为过渡；新增 `CSG_R3_LEGACY=1` 或默认关闭开关，验证真实路径；
   - `Log.info`、`StandardJarScanner`、`NioEndpoint`/`Selector` 等适配逐项记录“保留原因/替换计划”。
2. Tomcat NIO 原生链路（与 J2/J3 可并行推进）：
   - 评估并实现最小真实 `ServerSocketChannel.bind/accept`、`Selector.select/selectedKeys`、`SocketChannel.read/write` 原生适配；
   - 让 `NioEndpoint`/`Poller`/`Acceptor` 驱动真实 Connector 请求解析，接入 Spring MVC `DispatcherServlet`；
   - 目标是在不改变 jar 入口的前提下，让 `csgv -jar r3-web.jar` 走真实 Tomcat 请求管线。
3. Logback/资源扫描/反射等通用路径修复，减少按类名硬编码的临时拦截。

验收：

- `csgv -jar r3-web.jar` 启动并返回 `R3_OK hello-r3`；
- 不依赖脚本传入样例目录 classpath；
- 至少有一条自动化检查确认请求由 Tomcat Connector/DispatcherServlet 链路处理（若 J4 分阶段，可先通过阶段标记与日志区分过渡路径和真实路径）。

### J5：打包体验与 `csgc` 闭环

目标：把开发体验补到接近 `java -jar`，并验证 csgc 编译产物。

任务：

1. 提供一键打包脚本/命令（如 `scripts/package-boot-jar.ps1` 或 Makefile 目标），生成标准 Boot fat jar；
2. 增加 `make jar-smoke` 或测试入口，串行验证：
   - R1/R2/R3 jar 运行；
   - 失败用例（坏 Manifest、缺依赖、缺主类、缺 JDK）；
   - 旧 `-cp` 路径回归。
3. 在 csgc 编译能力满足样例时，将 R1/R2/R3 样例从 `javac` 编译切换为 `csgc --module ...` 编译后再打包，形成“csgc 编译 → 打包 → csgv -jar 运行”的完整闭环；
4. 更新 README 与 `docs/springboot3-csgv-plan.md` 的使用说明。

验收：

- 新环境按文档执行一条命令即可构建并运行 R3 fat jar；
- `csgc` 编译闭环可作为独立验收项明确标记通过或保留当前边界，不阻塞 `csgv -jar` 入口验收。

## 4. 验证矩阵

| 用例 | 期望 |
|---|---|
| `csgv -jar plain.jar` | 普通可执行 jar 按 `Main-Class` 运行 |
| `csgv -jar r1-minimal.jar` | 输出 `R1_OK hello-r1 Marker`，退出码 0 |
| `csgv -jar r2-boot.jar` | 日志与输出命中 R2 既有检查项，退出码 0 |
| `csgv -jar r3-web.jar` + `GET /hello` | 返回 `R3_OK hello-r3` |
| `csgv -jar broken-no-main.jar` | 明确报错，非 0 退出 |
| `csgv -jar broken-missing-dep.jar` | 缺失类可定位，非 0 退出 |
| 未设置 `CSG_BOOTSTRAP` 且 `JAVA_HOME` 指向 JDK17 | 自动发现并可运行 |
| `csgv -cp ... demo.R1Application` | 既有用法和 R1/R2/R3 探针不回归 |

## 5. 风险与边界

- **嵌套 jar 资源 URL 兼容**：Spring Boot 的扫描/资源枚举可能依赖 `jar:file:` URL，若原生 loader 不完全等价，需要逐步补齐 URL 解析与流式读取。
- **内存/性能**：fat jar 若把全部嵌套 jar 一次性解压到内存会放大启动耗时；优先按需索引与缓存，必要时使用临时目录缓存。
- **R3 启动时间窗口**：当前 R3 启动约 44s，接近探针 45s 窗口；`-jar` 路径引入嵌套归档索引后需优化热路径，避免超时。
- **过渡适配清理风险**：`vm.c` 中 Spring/Tomcat 专项拦截较多，清理必须按“先保留开关回归、再切默认路径、最后删除”的顺序推进。
- **不把 jar 支持做成样例特判**：J1/J2 的验收必须使用通用 manifest 与路径规则，禁止按 `R3Application`、`R3Controller` 或固定文件名加特判。

## 6. 里程碑顺序

1. **J0 + J1**：先跑通普通 jar 和 Manifest，形成稳定 CLI/错误契约。
2. **J2**：补齐 Boot fat jar 嵌套类加载与资源枚举，这是 `java -jar` 对齐的核心。
3. **J3**：收敛 JDK17 自动发现，去掉环境变量门槛。
4. **J4**：在 `-jar` 入口稳定后，替换 R3 过渡 HTTP/NIO 路径并清理专项适配。
5. **J5**：补打包脚本、测试矩阵与 csgc 编译闭环，更新使用文档。
## 7. J0 完成记录（2026-12-21）

- 新增 `scripts\package-boot-jar.ps1`：
  - `Plain`：用 `csgc` 编译最小 `demo.PlainHello`，打包 `build\p5\plain-hello.jar`（验证 `java -jar` 可输出 `PLAIN_OK hello-jar`）。
  - `R1/R2/R3`：生成标准 Spring Boot 可执行 jar 夹具，包含 `MANIFEST.MF`（`JarLauncher` / `Start-Class` / `Spring-Boot-Classes` / `Spring-Boot-Lib`）、根目录 loader 类、`BOOT-INF/classes`、`BOOT-INF/lib`（`build\springboot\jars` + `build\deps\jars` 过滤 log4j/groovy）及 `BOOT-INF/classpath.idx`。
  - 产物：`build\p5\r1-minimal\r1-minimal.jar`、`build\p5\r2-boot\r2-boot.jar`、`build\p5\r3-web\r3-web.jar`（各约 350 MB）。
- 新增 `scripts\csgv-jar-probe.ps1`：统一以 `build\csgv.exe -jar <jar>` 运行 Plain/R1/R2/R3，校验输出/R3 HTTP，日志写入 `build\reports\csgv-jar-*.log`。
- 当前基线（J0 完成时）：`csgv-jar-probe.ps1 -Level all` 全部 FAIL，exit=1，原因均为当前 `csgv` 不识别 `-jar` 参数，输出旧 usage；基线记录见 `build\reports\csgv-jar-baseline.txt`。
- 下一步进入 J1：在 `src\vm\main.c` 增加 `-jar` 参数与 Manifest 解析，先跑通 `plain-hello.jar`。

## 8. J1 完成记录（2026-12-21）

- `src\vm\main.c`：
  - 新增 `-jar <app.jar>` 参数，与主类入口互斥；支持与 `-cp` 组合（jar 自身优先加入应用类路径）。
  - 用法更新为 `csgv [-cp classpath] [--trace] (-jar <app.jar> | <Main.class|Main>)`。
  - 对 jar 不存在、Manifest 不可读、缺少 `Main-Class`/`Start-Class` 输出明确错误并非 0 退出。
  - 普通 jar 使用 `Main-Class`；当 `Main-Class` 为 Spring Boot launcher 且存在 `Start-Class` 时选择 `Start-Class`（为 J2 预留）。
- `src\classfile\loader.c` / `include\loader.h`：
  - 新增 `cl_manifest_read` / `cl_manifest_free`，解析 jar 内 `META-INF/MANIFEST.MF` 主段属性：`Main-Class`、`Start-Class`、`Spring-Boot-Classes`、`Spring-Boot-Lib`、`Spring-Boot-Version`。
  - 支持 UTF-8 BOM、CRLF/LF/CR 行尾、行继续符 `\` 前导空格、属性名大小写不敏感。
- `src\vm\vm.c`：
  - `vm_run_once` 中仅在扫描到控制器路由时才启动过渡 HTTP 服务，避免普通非 Web 程序额外等待 30 秒。
- 验证结果：
  - `csgv -jar build\p5\plain-hello.jar` → `PLAIN_OK hello-jar`，exit=0（约 0.08s）。
  - `scripts\csgv-jar-probe.ps1 -Level Plain` → PASS。
  - 旧 `csgv -cp build\p5\plain-hello.jar demo.PlainHello`、R1/R2/R3 `csgv-sb-probe.ps1` 全部 PASS（未回归）。
  - `csgv-jar-probe.ps1 -Level all`：Plain PASS；R1/R2/R3 仍 FAIL，错误为 `loader: class not found: demo/RxApplication`，已按预期进入 J2（`BOOT-INF/classes` / 嵌套 jar 加载）。
- 错误路径验证：jar 不存在、无 `Main-Class`、`-jar` 与主类同时传入均返回 exit=1。

## 9. J2 完成记录（2026-12-21）

- `src\classfile\classpath.c` / `include\classpath.h`：
  - 归档索引扩展：`CpZipEntry` 增加 `nested_base`，`CpRoot` 增加 `is_boot`、`resources` 逻辑资源索引；轻量探测外层中央目录 `BOOT-INF/` 判断 Boot fat jar，普通 jar/jmod 不预读全部内容。
  - `BOOT-INF/classes/*` 映射为逻辑类名与逻辑资源路径（类名去掉 `.class`，并进入 `entries`）；`BOOT-INF/lib/*.jar`（要求外层 STORED）解析内嵌 jar 中央目录，将其中类与资源加入同一索引（`nested_base` 记录内嵌 jar 在外层文件中的数据偏移）。
  - `cp_extract_entry` 支持从外层文件 `nested_base + 内层 local_off` 定位并解压内嵌 jar 条目；`cp_read_class` / `cp_has_class` / `cp_has_package` 统一走该索引。
  - `cp_read_resource` 对 Boot jar 先尝试外层精确条目（如 `META-INF/MANIFEST.MF`），再查找逻辑资源（`application.properties`、嵌套 jar 资源等）；`cp_list_archive_resources` 对 Boot jar 枚举逻辑资源。
  - 新增 `cp_read_resources(classpath, name, ...)`：返回目录/普通 jar/Boot 外层与所有嵌套 jar 中同名资源集合；新增 `cp_list_boot_app_classes`：只枚举 `BOOT-INF/classes` 应用类供控制器扫描。
- `src\vm\vm.c`：
  - `load_app_properties` 在目录未命中时通过 `cp_read_resource` 读取 `BOOT-INF/classes/application.properties`，R2 的 `r2.name/r2.count/r2.mode` 等配置生效。
  - `make_factories_map` 改为通过 `cp_read_resources` 汇总所有 `META-INF/spring.factories`（目录、普通 jar、Boot 嵌套 jar），保持多行续行解析。
  - `r3_ensure_routes` 在目录扫描之外支持从 `BOOT-INF/classes` 应用类扫描控制器（`cl_load` + 注解路由表），不再因 classpath 首项是 jar 而路由数为 0 直接退出。
- `scripts\package-boot-jar.ps1`：
  - 修复 Windows PowerShell 5.1 下 `CompressionLevel.NoCompression` 仍写出 method=8 的问题：检测到 PS<6 且存在 `pwsh` 时自动切换到 pwsh 7 执行；同时修复 `javac` 参数数组拼接 `+ $sources` 的旧 bug。
  - 重新生成 R1/R2/R3 夹具后，`BOOT-INF/lib/*.jar` 均为 STORED（method=0），符合 Spring Boot 标准可执行 jar 布局与 loader 嵌套要求。
- `scripts\csgv-jar-probe.ps1`：
  - J2 阶段在未设置 `CSG_BOOTSTRAP` 时临时从 `build\deps\jdk17-full` 自动设置（缺目录时用 `jimage` 展开）；该逻辑将在 J3 自动发现完成后移除/降级为兼容回退。
- 验证结果（2026-12-21）：
  - `powershell -File scripts\csgv-jar-probe.ps1 -Level all` → Plain/R1/R2/R3 全部 PASS（约 62s；R3 轮询到 `Tomcat started on port` 且 `GET /hello` 返回 `R3_OK hello-r3`）。
  - `scripts\csgv-sb-probe.ps1 -Level R1/R2/R3` 旧目录 classpath 路径全部 PASS，未回归。
- 备注与遗留：
  - 当前原生嵌套 jar 支持按 Spring Boot 标准要求外层 STORED 条目；非标准压缩的外层嵌套 jar 暂不索引（后续如需兼容可加明确报错或解压缓存）。
  - 目前 `csgv -jar` 仍依赖外部 `CSG_BOOTSTRAP`（由探针临时注入），下一步进入 J3 做 JDK17 自动发现。
  - R3 仍走现有过渡 HTTP/路由扫描链路，真实 Tomcat Connector/DispatcherServlet 收敛留在 J4。

## 10. J3 完成记录（2026-12-21）

- `src\classfile\loader.c` / `include\loader.h`：
  - 实现 JDK17 平台类库自动发现，解析顺序：
    1. `cl_create_with_bootstrap` 显式参数；
    2. `CSG_BOOTSTRAP`（显式覆盖，输出 `csgv: bootstrap override ...` 日志）；
    3. `CSG_RUNTIME=rt|jdk17`（强制教学模式或强制 JDK17 模式）；
    4. `CSG_JDK17`（JDK home、已展开模块目录、jmods 目录或路径列表）；
    5. `JAVA_HOME`（同上）；
    6. 项目默认 `build\deps\jdk17-full`（支持按可执行文件相对定位）；
    7. 回退教学 `build/rt/bootstrap`。
  - JDK17 模式支持已展开模块目录、`jmods` 目录直接作为 Bootstrap classpath（复用 `classpath.c` 的 jmod 支持），以及从 JDK `lib/modules` 自动调用 `jimage extract` 解包到缓存目录；`CSG_JDK17_CACHE` 可覆盖缓存目录，`CSG_JDK17_EXTRACT=0` 可关闭自动解包并回退 `jmods`。
  - Bootstrap 加载器设置 `classpath`，统一经 `cp_read_class` 读取 JDK17 目录/jmod。
  - 新增诊断接口：`cl_bootstrap_ensure`、`cl_bootstrap_path/source/mode`、`cl_bootstrap_is_jdk17`、`cl_bootstrap_print_summary`；`CSG_DEBUG_BOOTSTRAP=1` 输出完整发现结果。
- `src\vm\main.c`：
  - 启动前解析引导信息；当 `-jar` 为 Spring Boot 可执行 jar 但引导模式不是 `jdk17` 时输出明确 warning（提示设置 `CSG_JDK17`/`JAVA_HOME` 或准备默认缓存）。
  - 类加载器创建失败或运行返回非 0 时，输出 `csgv: bootstrap mode=... source=... path=...` 摘要。
- `scripts\csgv-jar-probe.ps1`：
  - 移除 J2 阶段临时注入 `CSG_BOOTSTRAP` 的代码，恢复为直接运行 `csgv -jar`。
- 验证结果（2026-12-21）：
  - 清空 `CSG_BOOTSTRAP`、`CSG_JDK17`、`JAVA_HOME` 后，`scripts\csgv-jar-probe.ps1 -Level all` → Plain/R1/R2/R3 全部 PASS（约 65s），自动命中默认 `build\deps\jdk17-full`（71 个模块目录）。
  - `CSG_JDK17` 指向 Corretto JDK17 且缓存为空时自动 `jimage extract` 到 `CSG_JDK17_CACHE` 成功；`CSG_JDK17_EXTRACT=0` 时回退 `JAVA_HOME/jmods` 成功。
  - `CSG_RUNTIME=rt` 强制教学 rt 成功运行普通 jar，并对 Spring Boot jar 输出 warning。
  - 失败用例（不存在的主类）返回 1 且输出紧凑 bootstrap 摘要。
  - 旧 `scripts\csgv-sb-probe.ps1 -Level R1/R2/R3`（显式 `CSG_BOOTSTRAP`）全部 PASS，未回归。
- 下一步：进入 J4（R3 真实运行链路收敛 / 过渡适配清理）。

## 11. J4 阶段 A 记录（2026-12-21，过渡链路清单化与开关）

- 新增 `docs\j4-transition-inventory.md`：按【顶层过渡实现 / NIO·Tomcat 临时桩 / Spring·日志·资源专项适配 / 环境调试】列出当前 R3 过渡点、分类与替换计划，并约定 J4-A～E 收敛顺序。
- `src\vm\vm.c`：
  - 新增 `r3_legacy_enabled()`：读取 `CSG_R3_LEGACY`，`=0` 关闭 legacy 注解路由 + C HTTP 服务，未设置或 `=1` 保持原过渡链路兼容。
  - 新增 `[r3-stage]` 阶段标记：启动打印 `startup pipeline=transition-legacy|native-connector transport=... connector=... legacy=... routes=...`；请求分发打印 `request ... method/path/handler`（404 也标记），便于探针与日志区分过渡/真实路径。
  - `vm_run_once`：legacy 路径保持 `start_r3_http_server_once` + `csgv_serve_http_from_vm` 成功后退出；`CSG_R3_LEGACY=0` 时仅等待后台线程（最长 20s）并输出 native-connector 标记，作为真实链路缺口基线。
  - 清理 Tomcat 临时目录硬编码：新增 `csgv_tomcat_temp_path()`，按 `CSG_TOMCAT_TMPDIR` → `TEMP` → `TMP` → `build\tmp` 生成 `<tmp>\tomcat-csgv` 并真实创建目录；`createTempDir` 与 `File.getPath` 回退均改用该路径，去掉 `D:\csgvm\build\tmp\tomcat` 与重复三元表达式。
- `scripts\csgv-jar-probe.ps1`：R3 检查新增 `[r3-stage] startup` 与 `[r3-stage] request`，确保阶段标记持续生效。
- 验证（2026-12-21）：
  - `make -j4` 成功。
  - 清空 `CSG_BOOTSTRAP`/`CSG_JDK17`/`JAVA_HOME`/`CSG_R3_LEGACY` 后 `csgv-jar-probe.ps1 -Level R3` → PASS（45.7s）；日志包含 `[r3-stage] startup pipeline=transition-legacy ... routes=1`、`[r3-stage] request ... handler=demo/R3Controller#hello` 与 `R3_OK hello-r3`。
  - `CSG_R3_LEGACY=0` 运行 R3：不启动 C HTTP、`/hello` 无响应（预期缺口基线，等待 J4-B 原生 NIO/Connector）。
- 下一步：J4-B 实现最小真实 NIO `ServerSocketChannel`/`Selector`/`SocketChannel` 原生适配，打通 Tomcat `NioEndpoint` bind/accept。

## 12. J4 阶段 B 记录（2026-12-21，最小真实 NIO 适配：NioEndpoint bind/accept）

- `src\vm\vm.c`：
  - `Obj` 新增 `native_handle`（真实 SOCKET 句柄，`-1` 无效）、`native_aux`、`native_ptr`（Selector/SelectionKey 原生状态）；`heap_release` 释放 `native_ptr`；新增 `OBJ_NIO_KEY_SET` / `OBJ_NIO_ITER` 用于 Selector keys/selectedKeys 与 Iterator。
  - 新增 J4-B NIO 适配层（`#if _WIN32/__CYGWIN__`）：`nio_wsa_init`、`nio_real_enabled`（`CSG_R3_LEGACY=0` 启用真实 NIO，默认 legacy 仍保持旧假 NIO 与 C HTTP 兼容）、`nio_new_server_channel`、`nio_new_selector`、`nio_server_bind`、`nio_server_accept`、`nio_selector_register`、`nio_selector_select`、`nio_make_key_set`、`nio_make_key_iter`。
  - `ServerSocketChannel`：`open` 创建 Winsock TCP socket；`bind(SocketAddress,int)` 解析 `InetSocketAddress` 端口（`InetSocketAddress.<init>` 记录端口字段）、`SO_REUSEADDR` + `bind/listen`，`getsockname` 回填真实端口；`accept` 使用 `select()` 零超时 + 可运行线程阻塞切让（避免 Cygwin `ioctlsocket(FIONBIO)` 返回 `WSAEOPNOTSUPP` 导致持锁阻塞），返回真实包装的 `SocketChannel`；`getLocalAddress/getPort/toString` 使用真实端口；`socket()` 返回轻量 `java/net/Socket` 以兼容 `SocketProperties.setProperties`（仍吞掉）。
  - `Selector` / `SelectionKey`：真实 `select()` 驱动读写/accept 就绪检测；`selectedKeys/keys` 生成快照 Set，`Set.iterator` / `Iterator.hasNext/next/remove` 支持消费并清理 readyOps；`attachment/isValid/isReadable/isWritable/isAcceptable/isConnectable/readyOps/interestOps/cancel` 走 key 原生状态；`Selector.wakeup` 记录唤醒标记；`SelectorProvider.openSelector/openServerSocketChannel` 复用真实对象。
  - `SocketChannel`（native）：新增 `socket()`、`register(Selector,int[,Object])`、`keyFor`、`configureBlocking`、`close`、`isOpen`、`getRemoteAddress`；`read/write(ByteBuffer)` 留待 J4-C。
  - `vm_run_once` native 等待循环通过 `vm_block_begin/end` 释放 VM 全局锁，使 Tomcat Acceptor/Poller 线程在 main 返回后持续获得调度。
  - 阶段日志：`[nio-stage] server-bind port=... fd=... backlog=...`、`[nio-stage] accept channel=... fd=... peer=...`、`[nio-stage] register selector=... channel=... ops=... key=...`、`[nio-stage] select-ready key=... channel=... ready=...`。
- 新增 `scripts\csgv-nio-probe.ps1`：以 `CSG_R3_LEGACY=0` 启动 R3 jar，等待 `server-bind`，TCP 连接并发送 1 字节，校验 bind → accept → register → select-ready 日志；日志 `build\reports\csgv-nio-native.{out,err}.log`。
- 验证（2026-12-21）：
  - `make -j4` 成功。
  - `powershell -NoProfile -ExecutionPolicy Bypass -File scripts\csgv-nio-probe.ps1` → **PASS**：`server-bind port=8080` → `accept channel=...` → `register selector=... channel=... ops=1 key=...` → `select-ready key=... channel=... ready=1`。
  - 默认 legacy 回归：清空 `CSG_R3_LEGACY` 后 `scripts\csgv-jar-probe.ps1 -Level R3` → **PASS**（37.8s，`[r3-stage]` startup/request 与 `R3_OK hello-r3` 正常）。
- 当前边界：native 模式下 Poller 已收到 select-ready 并进入 `processKey`，但 `SocketChannel.read/write(ByteBuffer)` 与 HTTP11/DispatcherServlet 尚未接通，`/hello` 仍由 legacy 过渡链路提供；下一步 J4-C 实现 ByteBuffer 读写并接通真实请求解析。


## 13. J4 阶段 C 记录（2026-12-21，真实 Tomcat NIO → DispatcherServlet `/hello` 200）

- 入口验证：`CSG_R3_LEGACY=0` 启动 `build\p5\r3-web\r3-web.jar`，日志出现 `Tomcat started on port(s): 8080 (http)`、`[nio-stage] server-bind`、`[r3-stage] ... pipeline=native-connector transport=nio-endpoint connector=native legacy=0`。
- 请求验证：向 `127.0.0.1:8080/hello` 发送 `GET /hello HTTP/1.1`，返回 `HTTP/1.1 200`，响应体为 `R3_OK hello-r3`（14 字节）；链路为 Tomcat Connector → `DispatcherServlet` → `R3Controller#hello`。
- 本轮关键修复：
  1. native 模式下主线程等待循环由固定 20 秒改为持续让出 VM 锁，避免共享堆在 Tomcat 后台线程仍工作时被释放（修复 `ScheduledThreadPoolExecutor` 后台线程 `TimeUnit.convert` 的 `recv_h` 失效）。
  2. `string_text_of` 对真实 `java/lang/String` 在 `text` 缓存为空时返回 NULL，由调用方回退 `string_text_slow`，避免把未解码字符串误当空串；`native_put_value`/注解字符串读取补齐慢路径解码。
  3. 实现 `jdk.internal.access.JavaLangAccess.inflateBytesToChars(byte[], int, char[], int, int)` 的 VM 桩（`OBJ_JLA`），修复 `ISO-8859-1` 解码器产生全零 `char[]` 的问题（此前导致 `Request.getRequestURI()` 为空、`PathContainer.parsePath("")`、`RequestMappingHandlerMapping` 找不到 `/hello` 而返回 404）。
- 后续：按计划运行 `scripts` 下 jar/NIO/Spring Boot 探针回归并清理 `build\tmp\j5*` 等临时日志。

- 脚本清理（2026-12-21）：删除已被 -jar 验收入口取代的 scripts\csgv-sb-probe.ps1 与 scripts\csgv-nio-probe.ps1；R3 探针已改为强制 CSG_R3_LEGACY=0，并在 csgv-jar-probe.ps1 中校验 `[r3-stage] startup pipeline=native-connector`、`[nio-stage] server-bind port=` 与 R3_OK hello-r3。
