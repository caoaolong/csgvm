# J4 过渡适配清单（R3 真实运行链路收敛）

> 目标：把当前 R3 能返回 `/hello` 的“过渡链路”逐项列清，区分【保留待替换】【通用能力缺口】【临时桩】，并按 J4 阶段给出替换顺序。
> 当前默认模式：`CSG_R3_LEGACY=1`（未设置时默认 1），仍走过渡链路（旧假 NIO + C HTTP）；`CSG_R3_LEGACY=0` 启用 J4-B 真实 NIO 适配并关闭注解路由表 + C HTTP 过渡链路，目前已完成 Tomcat `NioEndpoint` 的真实 bind → accept → Poller/Selector select-ready → SelectionKey register。

## 1. 过渡链路总览（当前默认）

1. `csgv -jar r3-web.jar` → `vm_run_once` 解释执行 Spring Boot/Tomcat 启动到 `Tomcat started on port(s): 8080`。
2. 主线程 main 返回后调用 `r3_ensure_routes`：扫描 classpath / `BOOT-INF/classes` 应用类的 `@RestController/@Controller` 与 `@*Mapping`，生成 `g_r3_routes[]`。
3. `start_r3_http_server_once` 启动 C 侧 Winsock HTTP 线程监听 `0.0.0.0:8080`。
4. 请求进入 `r3_dispatch_http`：在虚拟机内直接新建控制器实例并 `invoke_method_sync` 调用 handler，返回字符串；响应后 `g_r3_http_served=1`，`vm_run_once` 退出进程。
5. 日志以 `[r3-stage] startup/request pipeline=transition-legacy ...` 明确标注当前走的是过渡链路。

## 2. 清单

### A. 顶层过渡实现（J4 必须移除/替换）

| 位置（function / pattern） | 当前行为 | 分类 | 替换计划 |
|---|---|---|---|
| `src/vm/vm.c` 顶部 `r3_http_thread` / `start_r3_http_server_once` / `csgv_serve_http_from_vm` | C Winsock 监听 8080、轮询请求、驱动 VM 调度 | 过渡实现 | J4-C 移除，由 Tomcat `NioEndpoint` 真实 Connector 接收请求 |
| `r3_class_is_controller` / `r3_collect_routes` / `r3_scan_dir` / `r3_ensure_routes` | 自建注解路由表 | 过渡实现 | 路由注册交由 Spring MVC `RequestMappingHandlerMapping`，由 `DispatcherServlet` 分发 |
| `r3_dispatch_http` | 反射式新建控制器并直接调用 handler | 过渡实现 | 由真实 `DispatcherServlet#service` 调用 handler、完成参数/返回值处理 |
| `vm_run_once` 尾部 R3 gating | 有路由才起 C HTTP，服务成功后 `ExitProcess(0)` | 过渡实现 | 改成由真实 Tomcat 生命周期决定退出；`CSG_R3_LEGACY=0` 当前保留作缺口基线 |

### B. NIO / Socket / Tomcat 生命周期临时桩（J4-B 原生适配）

| 位置 / 类名 | 当前行为 | 分类 | 替换计划 |
|---|---|---|---|
| `ServerSocketChannel.open/getLocalAddress/socket/bind/configureBlocking/setOption/accept/close/register` | legacy：假对象；`CSG_R3_LEGACY=0`：J4-B 已实现真实 Winsock `socket/bind/listen/accept`（select 轮询避免阻塞持锁），`[nio-stage] server-bind/accept` 日志 | **J4-B 已实现（native 模式）** | J4-C 接入 Connector 后移除 legacy 假对象 |
| `SelectorProvider.openSelector/openServerSocketChannel`、`Selector.open/selectNow/select/wakeup/selectedKeys/keys/close` | legacy：空 Selector；J4-B native：真实 `select()` 轮询就绪事件、`selectedKeys/keys` 返回快照 Set、`Iterator` 可消费并清理 readyOps，`[nio-stage] select-ready` 日志 | **J4-B 已实现（native 模式）** | J4-C 补多路复用性能/取消键语义 |
| `SelectionKey.attachment/isValid/isReadable/isWritable/isAcceptable/isConnectable/readyOps/interestOps/cancel` | legacy：假值；J4-B native：真实 key 状态（attachment/channel/selector/ops/ready/valid） | **J4-B 已实现（native 模式）** | J4-C 补 connect/write 完整语义 |
| `java/net/ServerSocket` 的 bind/setReuseAddress/setReceiveBufferSize/setSoTimeout/setOOBInline/setPerformancePreferences/close | 弹栈返回/吞掉 | 临时桩 | 由真实 `ServerSocketChannel`/Socket 适配统一承载 |
| `InetSocketAddress.<init>`、`InetSocketAddress.getPort/getAddress/toString` | 固定 8080 / null | 临时桩 | 解析真实 host/port 并保留端口字段 |
| `SocketProperties.setProperties` | 弹栈 | 临时桩 | 保留字段写入或真实 Socket 选项映射 |
| `TomcatEmbeddedContext.load(Wrapper)`、`Wrapper.load()` | 直接吞掉/弹栈 | 临时桩 | 允许真实类加载，仅保留必要的最小兼容 |
| `StandardJarScanner.scan(...)` | 直接吞掉，不做扫描 | 临时桩（性能/兼容） | 改为通过 `cp_list_archive_resources`/类加载器做真实资源扫描 |
| `NioEndpoint`/`Poller`/`Acceptor` 未真实阻塞 | 线程启动后无真实监听 | 能力缺口 | 在真实 NIO + 可运行线程调度上打通 Connector |
| `SocketChannel.read(ByteBuffer)/write(ByteBuffer)` 等 NIO 通道方法 | J4-B 仅完成 `configureBlocking/socket/register/keyFor/close/isOpen/getRemoteAddress`；`read/write` 尚未适配，Poller 收到 select-ready 后进入 processKey 但 HTTP 请求解析会失败 | 能力缺口（J4-C 首要） | 基于 ByteBuffer 字段 + winsock recv/send 实现，接入 Tomcat `NioChannel` → HTTP11 解析 |

### C. Spring Boot / 日志 / 资源专项适配

| 位置 / 模式 | 当前行为 | 分类 | 替换计划 |
|---|---|---|---|
| `AutoConfigurationImportSelector.getCandidateConfigurations` / `getExcludeAutoConfigurationsProperty` | `server.port` 存在时仅返回 `ServletWebServerFactoryAutoConfiguration`；否则返回 dummy | 专项收缩桩 | 按 `META-INF/spring/org.springframework.boot.autoconfigure.AutoConfiguration.imports` 真实加载并过滤 |
| `StartupInfoLogger` 拦截日志 | 打印 `Starting ... using Java 17` / `Started ... in 0.123 seconds` | 可保留的日志兼容（需复核时间字段） | 后续改用真实 `System.nanoTime` 计算 |
| `LoggerFactory.loadExplicitlySpecified` / `LogbackServiceProvider` | 直接构造 Logback provider；R3 仍有 `Failed to instantiate LoggerContext` NPE 噪声 | 部分桩 | 修复 Logback 初始化通用路径，移除按类名硬编码 |
| `LogFactory.getLog`、`Logger.getLogger`、`StringManager.getString*` | 假 Logger / 返回 key | 桩 | 接真实 SLF4J/Logback；`StringManager` 走真实资源包或最小消息表 |
| `ClassPathResource.getInputStream` | 用 `cp_read_class`/`read_classpath_file` 读资源 | 通用资源适配 | 继续保留并扩展到 `ClassLoader.getResourceAsStream` |
| `Class.getResource`、`Module.getResourceAsStream` | 返回 null | 能力缺口 | 用 ClassLoader/Boot 资源索引实现 |
| `Class.getModule`、`ModuleLayer.configuration`、`Configuration.modules`、`Module.isNamed` | 假 Module/Configuration/Set | 桩 | 补最小真实 `java.lang.Module`/ModuleLayer 模型 |
| `File.createTempDir`、`File.getPath/getAbsolutePath/getCanonicalPath`、`mkdirs/mkdir/exists/isDirectory` | 路径曾硬编码 `D:\csgvm\build\tmp\tomcat`，且目录/文件状态恒真 | 部分已清理 | 已改为 `CSG_TOMCAT_TMPDIR`/`TEMP`/`TMP` → `<tmp>\tomcat-csgv` 并真实建目录；后续减少 File 状态恒真桩 |
| `MutablePropertySources.replace` | 吞掉 | 临时桩 | 复核调用点后走真实集合替换 |
| `ConfigurationClassUtils.checkConfigurationClassCandidate` | 特判递归调用真实方法 | 兼容桥接 | 复核并抽象为通用反射/类解析路径 |
| `WebApplicationType.deduceFromClasspath` | 特判 `spring.main.web-application-type=none` | 合理语义适配（待复核） | 保留最小特判或由真实类探测覆盖 |
| `SpringFactoriesLoader.loadFactoriesResource` | 调 `make_factories_map` | 通用能力 | 保留并扩展真实 factories 加载 |
| `SpringApplication.deduceMainApplicationClass` | 返回当前主类 Class 对象 | 兼容桥接 | 用真实堆栈/主类上下文替代 |
| `TomcatWebServer.getContextPath` | 返回空串 | 临时桩 | 返回真实 contextPath 字段 |
| `Object.<init>`（Bootstrap 无真实方法时弹 this） | 弹栈兼容 | 必要兜底 | 保留，补真实 `java/lang/Object.<init>` 空实现即可去掉 |

### D. 环境/路径与调试

| 项 | 状态 | 说明 |
|---|---|---|
| `CSG_R3_LEGACY` | 已新增 | 默认 1；`=0` 关闭过渡 HTTP/路由分发，验证原生路径缺口 |
| `[r3-stage]` 阶段标记 | 已新增 | startup/request 均输出 pipeline/transport/handler，探针 R3 强制检查 |
| `CSG_TOMCAT_TMPDIR` | 已新增 | 覆盖 Tomcat 临时目录；未设时用 `TEMP`/`TMP`，仍失败回退 `build\tmp` |
| `CSG_R3_ROUTES` / `CSG_DEBUG_EP` / `CSG_DEBUG_RES` / `CSG_DEBUG_BEANS` / `CSG_TRACE_TOM` | 保留 | 仅调试输出，不改变行为 |

## 3. J4 分阶段收敛顺序

- **J4-A（本次完成）**：清单化 + `CSG_R3_LEGACY` 开关 + `[r3-stage]` 阶段标记 + 探针校验 + 清理 Tomcat 临时目录硬编码。默认行为保持 R3 通过；`CSG_R3_LEGACY=0` 记录真实路径缺口基线。
- **J4-B（本次完成）**：实现最小真实 `ServerSocketChannel`/`Selector`/`SelectionKey`/`SocketChannel` 原生适配（Winsock + `Obj.native_handle` + 可运行线程调度），让 `NioEndpoint` 真实 bind/listen/accept 并完成 Poller 注册与 select-ready。
- **J4-C**：实现 `SocketChannel.read/write(ByteBuffer)`，接通 Tomcat Connector HTTP 解析与 Spring MVC `DispatcherServlet`，让 `/hello` 由真实请求链路返回；移除 `r3_http_thread` 与注解路由直调。
- **J4-D**：修复 Logback 初始化、资源扫描、Class/Module 资源与反射通用路径，逐项删除 C 类桩；切换 `CSG_R3_LEGACY` 默认值为 0 并更新探针断言为真实链路标记。
- **J4-E**：回归 `csgv-jar-probe.ps1 -Level all` 与旧 `csgv-sb-probe.ps1`，补充真实链路自动化检查，更新 `docs/jar-exec-plan.md` 完成记录。
