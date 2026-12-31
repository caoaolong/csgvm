# CSGVM

产品级 JVM：**csgc**（编译器）+ **csgv**（字节码 VM）+ **csgp**（反汇编）+ **csgz**（fat jar 打包）。`rt/` 存放 pig 运行闭包用到的 JDK17 类与资源，作为默认引导类库。

- 指令与实现范围以 [`docs/opcodes.md`](docs/opcodes.md) 为唯一清单。
- 回归：`make test`（`tests/cases/`）。
- 互通 smoke：`make smoke`（`tests/smoke/`；缺 JDK 时跳过对应轨）。
- 打包工具：`make csgz` 生成 `build/csgz`。将 csgc/class 目录与依赖打成 Spring Boot fat jar：
  ```powershell
  .\build\csgz.exe -o app.jar --classes <classdir> --lib <jars或目录> --loader <已有Boot jar或loader目录> --start-class <MainClass>
  ```
  不带 `--start-class` 时生成普通可执行/资源 jar（`--main` 指定 `Main-Class`）。Boot 模式输出 `BOOT-INF/classes`、`BOOT-INF/lib`、`BOOT-INF/classpath.idx` 与 Manifest（`JarLauncher`/`Start-Class`）。
- Spring Boot 3 基座（P0）与 P1 语法全覆盖，详见 [`docs/springboot3-plan.md`](docs/springboot3-plan.md)：
  - 依赖缓存（不入库）：`powershell -File scripts\p0-deps.ps1` → `build/deps/jars`（493 个 jar）与各模块 `.cp`；
  - 裁剪 JDK17 编译视图：`python scripts\p0-jdk-scan.py --jdk <JDK17目录>` → `build/deps/jdk17-used`（4648 个闭包类，仅作编译期平台元数据，不进教学 `rt`/产物）；
  - 真实 JDK17 平台与外部分析：`csgc --platform jdk17 <src>`（读取项目 `rt`；或 `--platform build\deps\jdk17-used`、`--platform <jmods目录>`）；`-cp`/`--classpath` 支持目录、`.jar`/`.zip`、`.jmod`；
  - 模块批编译：`csgc --module <srcroot> -d <out> --platform ... -cp ... [--parameters]`（UTF-8、跨包循环引用、按包目录输出、`--parse-only` 探测语法）；
  - P1 语法全覆盖（只到 AST）：支持 `import static`、注解声明/使用、嵌套/局部/匿名/限定内部类、真实 enum 语法、`instanceof` 模式绑定、switch 表达式/箭头 case/`yield`、record/紧凑构造器、sealed/`permits`、文本块、数组初始化器、内嵌赋值表达式等 Java 17 语法；`--parse-only --ast -o <json>` 可导出新结构 AST；
  - 解析基线：`powershell -File scripts\p0-baseline.ps1` → `build/reports/sb-baseline.md`（核心 4 模块 **2170/2170 = 100%**；`spring-boot-project` 全部 main **3430/3430**；全树 main 含测试/构建源码 **3839/3839**）；
  - P1 语法/AST 冒烟：`make test-p1`（`tests/p1_syntax.java` + `--parse-only --ast` 检查新增节点）；
  - 基座冒烟：`powershell -File scripts\p0-smoke.ps1`（裁剪视图/jmods、Spring jar、循环跨包模块与 `MethodParameters`）。

## 嵌入接口

`csgv` 也提供面向对象风格的 C 句柄；方法直接声明为 `csg_vm_t` 的函数指针成员：

```c
csg_vm_t *vm = csg_vm_create("classes");
int rc = vm->run(vm, "Main");
vm->destroy(vm);
```

同一个句柄可重复运行；每次调用使用独立的类加载器、堆和调用栈。旧入口 `vm_run_class(classpath, entry)` 仍保留。

对标不是做成 OpenJDK，而是在「常见课堂程序」与「能跑一批 javac 产物」上对齐语义。

---

## 已知语义差异（定稿）

下列差异**有意保留**为教学简化，不视为回归缺陷；要改须同步改里程碑与用例。细节亦见 [`docs/opcodes.md`](docs/opcodes.md)「与 JVM 的语义差异」。

| 项 | csgc / csgv 行为 | 与 javac / Java 的差别 | 锁定 |
|----|------------------|------------------------|------|
| **ConstantValue** | **csgc** 仍不写该属性：`static final` 在 `<clinit>` 里 `putstatic`。**csgv** 在 Prepare 读取并应用 javac 的 `ConstantValue`（`I/J/F/D/String`）。 | javac 常写 `ConstantValue`；使用处或折成立即数或 `getstatic` | `diff_clinit_const`；smoke `cv_static`（javac→csgv）+ csgc 产物仍无该属性 |
| **finally × return/break** | 带 `finally` 的 try/catch/finally 内禁止 `return`/`break`/`continue`（复制块实现）。**永久简化**，不做完整 Java「穿过 finally 仍执行」语义。无用户 `finally` 的 try-with-resources 支持 `return`/`break`/`continue` 穿过并自动关闭资源。 | Java 允许，finally 仍执行 | `try_finally_return` / `try_finally_break` |
| **覆写判定** | 同名 + 参数类型，且返回类型兼容（引用可协变；`void` 仅对 `void`） | 与 JLS 覆写返回类型规则对齐（不做 bridge） | `override_ret_bad` |
| **assert** | 默认**始终检查**；无 `-ea` / `-da` 门控 | 需 `-ea` 才启用 | 教学简化 |
| **enum** | 自包含 `final class` + `values`/`$ordinal`/`$name` 最小集；**不**继承 `java/lang/Enum` | 完整 JLS enum 挂 `Enum` 父类 | 半步实现；见 `enum_basic` |
| **synchronized** | 单线程可重入（对象/类持有计数）；无多线程、无 `wait`/`notify` | 完整管程与 JMM | `sync_block` / `sync_reenter` / `sync_throw` |
| **Lambda 捕获** | 捕获值在创建时按值复制；捕获的局部须 **effectively final**（含方法引用接收者） | 与 JLS 15.27.2 对齐 | `lambda_efinal_bad` |
| **函数式接口** | 支持本编译单元与 classpath 上的外部接口，取唯一非 `Object` 抽象方法；外部泛型 SAM 按接收者实参/捕获边界细化，lambda 形参按捕获上界检查，返回类型按 `R` 实参检查；方法自有 `<X>` 位于函数式返回位置时可从 lambda/方法引用实现返回类型反向绑定并细化 `instantiatedMethodType`，原始返回类型按 `Integer` 等包装类型装箱推断，包装实现返回值用于原始 SAM 时允许拆箱适配；方法引用按形参逆变与返回协变匹配；字节码同时写出擦除 SAM 类型与捕获特化的 `instantiatedMethodType`，lambda 实现方法保留特化形参/返回描述符，外层泛型方法返回擦除值后补 `checkcast` | 任意 `@FunctionalInterface`、完整捕获转换、多返回类型的完整 lub、完整泛型桥接选择与所有装箱/拆箱组合上下文 | 教学简化；见 `lambda_*`、`CallGenericPolyCapture`、`CallGenericFunctionReturn`、`CallGenericMethodInferReturn`、`BoxUnboxMethodRef` 用例 |
| **Lambda 引导** | 只实现 `LambdaMetafactory.metafactory`；JDK 运行时按 SAM/实例化类型生成适配，csgv 合成代理在窄实现句柄前补 `checkcast`，并在原始/包装返回类型不一致时补 `valueOf` 或 `checkcast + xxxValue()`；不实现 `altMetafactory`、类层次显式 bridge 方法生成、marker、序列化 | 完整 `altMetafactory` 语义 | 教学子集；见 `BoxUnboxMethodRef` |
| **包与名称解析** | 支持 `package a.b;` 与 `import`（单类型导入 `import a.b.C;`、按需导入 `import a.b.*;`）；简单类名按「本单元声明 → 单类型导入 → 同包 → 按需导入（含隐式 `java.lang`）→ 默认包」解析，import 找不到类/包、重复冲突、与单元声明冲突、多按需导入歧义均编译报错。**不支持** `import static`、嵌套类（含嵌套类导入） | 完整 JLS 6.5.5 / 7.5（含 `import static`、嵌套类） | `pkg_basic`、`import_single`、`import_ondemand`、`import_duplicate`、`import_unknown_class`、`import_unknown_pkg`、`import_conflict_unit`、`import_static_bad`、`import_syntax_bad`、`import_late_bad` |
| **外部类成员方法** | classpath / Bootstrap 上的外部类实例/静态方法按 class 文件描述符解析：沿 super 链与父接口图按 JLS 查找顺序（精确适用 → varargs 打包 → 同参数个数 → 同名）选方法，复用参数宽化与重载适用性检查，校验 static 调用与访问控制；接口静态/接口接收者发 `invokeinterface`/接口常量池形式的 `invokestatic`，类接收者继承到的接口默认方法走 `invokevirtual`；支持外部 `I.super.m()` 的 `invokespecial` + `InterfaceMethodref`，并拒绝经该路径调用抽象/静态/私有方法；具体类实现外部接口时，会沿本地类链、外部父类链和接口默认方法检查抽象方法是否已实现；本地子类也可直接以简单方法名、`this.m()` 或 `super.m()` 调用外部父类的继承方法，其中 `super.m()` 生成 `invokespecial`；直接 `implements` 外部接口的本地类也能以简单方法名、`this.m()` 或显式接收者调用继承的默认方法，接口 `static` 方法不按实现类继承方法解析；多个外部接口提供同名默认方法时按接口 `extends` 图做极大特化过滤，无法唯一选择时报 `inherits unrelated defaults`，子接口重新声明为抽象方法会覆盖父接口默认实现；外部接口/类的实例与静态方法也可作为绑定或未绑定方法引用目标，接口目标生成 `REF_invokeInterface`，外部构造器可作为构造器方法引用目标并生成 `REF_newInvokeSpecial`；私有接口方法引用、通过实例绑定引用静态方法分别按访问控制和绑定形态报错；外部类型赋值与实参子类型检查会遍历 `implements` 接口；读取并保留类、字段、方法的 `Signature` 属性，查找时跳过 `ACC_BRIDGE` 桥方法；可解析外部类继承签名中的直接类型实参，沿多级父类链和接口继承链建立类类型变量替换，并应用到继承字段、方法形参与返回类型；字段和方法返回的嵌套参数化签名会继续保留，链式字段/方法调用可把接收者的外层实参作为下一级泛型声明映射；同一泛型 raw 类型的具体实参按不变性检查，`? extends B` / `? super B` 按最小包含规则校验；raw 外部子类可沿多级 `extends` / `implements` Signature 映射到参数化父类型并继续校验父类实参；`? extends` / 无界通配符接收者调用直接使用该类型变量的写入形参（如 setter）时，除 `null` 外拒绝传值；`Pair<T,T>`、`Consumer<T>` 等不变嵌套位置会递归识别，`? super` 接收者向这类位置传已构造的嵌套对象也按捕获不变性拒绝，而方法签名显式声明的 `? super T` 使用点通配符仍走边界包含检查；lambda/方法引用等多态实参改为展开外部 SAM 做目标推断：`? extends` 捕获按上界输入，`? super`/无界捕获按 `Object` 上界检查 lambda 体和方法引用实现形参，显式 lambda 形参不能声明成捕获类型，外部泛型 SAM 的接口实现描述符按擦除生成、实例化方法类型保留特化签名；`<T> T m(T)` 这类方法自有变量可按非多态实参推断，擦除调用或字段读取后按需补 `checkcast`；`String` 方法统一走这条路径 | csgc 源码尚不能声明泛型类型参数；完整通配符捕获、raw 类型未检查转换警告、顶层数组元素变量、泛型构造器、泛型 varargs、完整桥接选择与调用点显式类型实参仍未实现；成员字节码描述符仍按擦除生成 | `external_method`（`CallExt` / `ExtHelper`）、`external_member`（`AIDefaultApi` / `AIDefaultImpl` / `AIDefaultCaller` / `AIContractApi` / `AIContractBase` / `CallIfaceInherit` / `AExtInheritBase` / `AExtMiddle` / `CallExtInherit` / `CallIfaceDefaultInherit` / `AIDefaultSpecialBase` / `AIDefaultSpecialChild` / `CallIfaceSpecial` / `CallIfaceRef` / `CallExtCtorRef` / `CallGenericInfer` / `CallGenericInherit` / `CallGenericHierarchy` / `CallNestedGeneric` / `CallGenericWildcard` / `CallGenericWildcardSetter` / `CallGenericPolyCapture` / `CallGenericFunctionReturn` / `CallGenericMethodInferReturn` / `CallRawSubclassGeneric`）、`external_member_bad`（`CallIfaceAbstract` / `CallIfaceStatic` / `CallIfaceMissing` / `CallIfaceStaticInherit` / `CallIfaceConflict` / `CallIfaceDefaultAbstractOverride` / `CallIfaceRefPrivate` / `CallIfaceRefStaticBound` / `CallGenericArgBad` / `CallGenericFieldBad` / `CallGenericIfaceArgBad` / `CallNestedGenericBad` / `CallGenericInvariantBad` / `CallNestedInvariantBad` / `CallGenericWildcardBoundBad` / `CallGenericWildcardSuperBad` / `CallRawSubclassInvariantBad` / `CallRawSubclassWildcardBad` / `CallRawSubclassIfaceBad` / `CallGenericWildcardSetterBad` / `CallGenericNestedPairCaptureBad` / `CallGenericConsumerCaptureBad` / `CallGenericSuperConsumerCaptureBad` / `CallGenericPolyLambdaExplicitBad` / `CallGenericPolyLambdaSuperBoundBad` / `CallGenericPolyMethodRefSuperBad` / `CallGenericFunctionLambdaReturnBad` / `CallGenericFunctionMethodRefReturnBad` / `CallGenericMethodInferMismatchBad` / `CallGenericMethodInferBoxingBad`） |
| **外部构造器与字段** | `new Ext(args)`、`super(args)`、本地 `this(...)`/`super(...)` 从目标类 `<init>` 描述符选构造器并检查实参、访问权限、抽象类/接口实例化；`Ext::new` 构造器方法引用按 SAM 形参匹配 `<init>` 并生成 `REF_newInvokeSpecial`；松散 varargs 调用会自动生成长度、`newarray`/`anewarray`、下标和数组存储，class 文件方法标志写出 `ACC_VARARGS`；外部实例字段与静态字段支持读、写、复合赋值，沿 super/接口链查找声明类，生成 `getfield/putfield/getstatic/putstatic`，并检查字段访问权限、static 访问方式、`final` 写保护和赋值类型；泛型父类实参可细化字段类型，嵌套参数化字段也能把实参传递给下一级字段读取和写入；字段写入使用擦除 `putfield/putstatic` 描述符并做细化赋值检查，`? extends` / 无界通配符接收者的字段除 `null` 外禁止写入；支持 `a.b.c = v` 形式的嵌套字段赋值 | record 组件、泛型桥接方法自动选择仍简化 | `external_member`（`CallMember` / `AMemberBox` / `AMemberBase` / `CallExtCtorRef` / `CallGenericInherit` / `CallNestedGeneric` / `CallGenericFieldWrite`）、`external_member_bad`（构造器参数/个数/私有访问、字段私有/final/类型错误、`CallGenericFieldBad` / `CallNestedGenericBad` / `CallGenericWildcardWriteBad`） |
| **异常层次宿主** | `java.lang.*` 异常层次是真正的 Bootstrap 类（二进制名 `java/lang/X`，源码在 `rt/java/lang/`）；`AssertionError` 仍挂 `RuntimeException` | `java.lang` 由 JDK 提供 | `pkg_basic` / smoke `TryCatch` |
| **native 方法** | 接受 `native` 修饰符：csgc 置 `ACC_NATIVE`、不写 Code；csgv 用内部注册表按 `(类, 方法名, 描述符)` 查实现，查不到即报错。**无 JNI**：没有 `System.loadLibrary`、没有 `RegisterNatives`，也不链外部库 | JNI 与 `java.lang.reflect` 的 `native` 全套 | smoke `native`（两轨形态一致） |
| **`System` / `PrintStream`** | `java.lang.System`（`out`/`err` 静态字段）与 `java.io.PrintStream`（`fd` + `print`/`println` 的 native 方法）都是 Bootstrap 里的真类文件；`System.out` 因此是普通 `getstatic`，打印是普通 `invokevirtual` | JDK 里的同类是 `final` 类 + `FilterOutputStream` 继承链 + `Charset` 编码 | smoke `NativePrint`（stdout/stderr 两轨同源） |
| **最小包装类** | `Boolean`/`Byte`/`Character`/`Short`/`Integer`/`Long`/`Float`/`Double` 是 Bootstrap 真类；数值包装类继承最小 `java/lang/Number`（提供可被子类覆盖的 `intValue()` 入口），全部包装类实现 `java/io/Serializable`，并含对应 `value` 字段、构造器、`valueOf` 与取值方法，用于装箱/拆箱推断、显式 cast、引用宽化和 csgv 方法引用返回适配 | 完整 `Number` 数值转换 API、包装类缓存、全部接口与 JDK 成员 | `BoxUnboxConvert`、`BoxUnboxMethodRef`、`TernaryBoxConvert`、`TernaryWrapperJoin`、`BoxCastConvert`、`BoxWidenNarrowBad`、`CallGenericMethodInferReturn` |
| **打印排版** | `print`/`println` 直接按描述符排版：`Z`→`true`/`false`、`C`→单字符、`B/S/I`→十进制、`J`→十进制、`F`/`D` 常见有限值对齐 Java（整数值带 `.0`，`NaN`/`Infinity` 同名），其余暂用 `%.9g`、`null`→`null`、实例→类名、`String`→内容；无 `printf`/`format`、无 `System.in` | `PrintStream` 走 `String.valueOf` + `Charset` + 本地化；完整浮点最短表示仍未实现 | smoke `NativePrint`、`NumericConvert` |
| **窄整数、转换与复合赋值** | 支持标量 `byte`/`short`/`char`（描述符 `B/S/C`）、数值宽化（`i2l/i2f/i2d`、`l2f/l2d`、`f2d` 等）与显式窄化/截断 cast（含 `i2b/i2s/i2c`）。普通赋值/返回/字段/数组写入按 javac 口径：仅可表示的编译期 `int` 常量允许隐式窄化，其余要求显式 cast；`+=`、`-=`、`*=`、`/=`、`%=`、位运算和移位复合赋值自动补结果窄化。方法/构造器/varargs 实参只做调用宽化，不做隐式窄化；赋值/返回/调用/字段写入/数组元素上下文中的原始值可装箱到 `Object` 或精确包装类型（AST 合成 `Wrapper.valueOf`），精确包装值也可在这些目标上下文及算术、一元运算、混合原始比较中拆箱（AST 合成 `xxxValue()`）；`int -> long` 等数值宽化可与装箱组合为 `Long`/`Number`/`Object`，包装引用支持到 `Number`、`Serializable`、`Object` 的引用宽化，但 `Number` 不能隐式窄化回具体包装类，两个包装引用做 `==`/`!=` 仍保留引用比较；调用、赋值、返回、字段写入和数组元素兼容检查中均严格区分 `boolean` 与 `int`，`Integer` 也不能拆成 `boolean`，即使二者共享 JVM int 槽也不能隐式互通；三元表达式支持数值提升、布尔分支、包装/原始混合分支拆箱、不同数值包装分支双侧拆箱提升、`Boolean` 与数值包装等跨体系包装引用的 `Serializable` 公共接口合并、`Boolean` 条件拆箱、引用公共父类型结果的分支装箱、简单引用子类型/null 合并与常量三元窄化，方法/构造器实参中的嵌套三元可按选定形参递归下传目标类型，引用汇合分支统一补型以匹配 StackMap 帧，控制流/异常边汇合支持公共父类、极大特化接口与数组组件 lub 验证类型合并；数组在 sema 赋值中直接实现 `Cloneable`/`java.io.Serializable`，构造器入口与 `super/this` 调用跟踪 `uninitializedThis` 验证类型及其别名初始化；显式 cast 支持精确包装拆箱（拆箱后仅允许同类型或宽化）、精确装箱以及装箱后向 `Number`/`Serializable`/`Object` 的引用宽化，并在编译期拒绝无继承/实现关系的 final 包装类型互转，需要窄化拆箱或装箱前数值转换时按 JLS 嵌套原始 cast；`++/--` 支持前缀/后缀、局部/静态字段/实例字段/数组元素及 `for` 更新表达式，`B/S/C` 运算后按变量类型截断回存。`final` 局部变量与 `static final` 字段若初始化式本身是常量表达式，可被记录为整数/字符/`long`/`boolean` 常量；整数常量参与编译期窄化判断，布尔常量可进入三元条件，`switch` 标签支持常量名、静态字段名和常量算术表达式。运行期初始化、非 final、实例字段、浮点和 `String` 暂不折叠。`byte[]`/`short[]`/`char[]` 保留精确元素类型，字节码使用 int 槽和 `baload/saload/caload` 等指令 | 完整 JLS 常量变量体系（`String`/浮点常量、常量表达式完整类型推断）、`switch` 的 `long`/枚举/字符串选择器、JLS 重载分阶段解析、完整 JLS 引用 lub/交叉类型、装箱与窄化/宽化组合的完整 JLS cast 上下文、三元 poly 类型推断 | `TernaryBoxConvert`、`TernaryWrapperJoin`、`TernaryWrapperJoinBad`、`TernaryBoxBooleanBad`、`TernaryNumberUnboxBad`、`BoxCastConvert`、`BoxCastNumberBad`、`BoxCastBooleanBad`、`BoxCastNarrowUnboxBad`、`BoxCastWidenBoxBad`、`BoxCastWrapperSiblingBad`、`BoxCastBooleanNumericBad`、`BoxUnboxConvert`、`BoxUnboxMethodRef`、`BoxUnboxBooleanBad`、`BoxWidenNarrowBad`、`narrow_const`、`const_var_narrow`、`const_var_range_bad`、`const_var_runtime_bad`、`const_field_range_bad`、`const_field_nonfinal_bad`、`switch_const_names`、`switch_nonconst_bad`、`switch_long_bad`、`narrow_nonconst_bad`、`invoke_narrow_bad`、`method_overload`、`invoke_bool_int_bad`、`invoke_bool_to_int_bad`、`assign_int_to_bool_bad`、`assign_bool_to_int_bad`、`return_int_to_bool_bad`、`return_bool_to_int_bad`、`field_int_to_bool_bad`、`field_bool_to_int_bad`、`array_bool_int_bad`、`compound_assign`、`varargs_primitive`、`ternary_numeric`、`ternary_narrow_bad`、`incdec`、`incdec_final_bad`、`incdec_type_bad`、`incdec_lvalue_bad`；smoke `CompoundAssign`、`VarargsPrimitive`、`TernaryNumeric`、`IncDec`、`ConstFold`、`SwitchConstNames`、`NumericConvert`、`ControlFlowMerge`、`StackMapMerge`、`CtorUninit`、`ArrayInterfaces` |
| **`char` 链** | `char` 字面量、局部变量、参数、返回值、字段、`char` 拼接与 `PrintStream.print(char)/println(char)` 已打通；`String.charAt(int)` 返回 `C`，越界抛 `StringIndexOutOfBoundsException` | 完整字符编码与 `Character` API | `char_basic`、`array_char`；smoke `CharAt`、`NumericConvert` |
| **`final` 语义** | 字段与局部 `final` 已支持：class 写 `ACC_FINAL`；final 局部声明后不可再赋值；`static final` 只能声明处初始化，实例 `final` 只能在声明处或**本类**构造器里赋值一次（方法内赋值、构造器二次赋值、已有初始化表达式再赋、子类写父类 final 均编译报错）。**未做**：final 形参、final 方法/类的 `ACC_FINAL`、blank final「每个构造器必赋值」的确定赋值分析（漏赋时保持零默认值） | JLS 4.12.4 / 8.3.1.2 / 8.8 | `final_basic`、`final_local_assign`、`final_field_assign`、`final_field_twice`、`final_field_init_ctor` |
| **`String` 对象化（S3 第一阶段 + S3h 常用查询）** | `java/lang/String` 是 Bootstrap 真类，内部为 `private final char[] value`；`ldc`/String `ConstantValue`/拼接结果都是真实 `String` 实例，驻留字面量按文本去重；`length`/`equals`/`hashCode`/`charAt`/`substring`/`indexOf`/`concat` 走 native 注册表；下标越界抛 `StringIndexOutOfBoundsException`，`concat(null)` 抛 `NullPointerException`。csgc 对 String 实例方法按 `String.class` 描述符生成普通 `invokevirtual`。**未做**：`new String(...)` 构造器、`valueOf`/`intern`/`replace`/`split`、`StringBuilder` 与完整字符编码 API | JDK 完整 `String` API；JDK 9+ 紧凑 `byte[] + coder` 表示 | `string_methods`、`string_api`、`char_basic`；smoke `StringMethods`、`StringApi`、`CharAt`（javac→csgv、csgc→java 两轨） |
| **空接收者方法调用** | `invokevirtual`、`invokespecial`、`invokeinterface` 在方法解析后检查接收者；`null` 接收者抛出可被 Java `catch` 捕获的 `java/lang/NullPointerException`。`invokestatic` 没有接收者，不做此检查 | JVMS 6.5 各 invoke 指令的运行时异常约定 | `npe_invoke`、`npe_invoke_catch`；smoke `InvokeNpe` |

**数组协变（L1 已支持）：** `Object[]`、本单元 `T[]`/`T[][]`/`T[][][]`、`String[]`→`Object[]` 等；`instanceof`/`checkcast`/`aastore` 按组件子类型检查。四维与任意 JDK 类数组仍不做。

---

## 整体规划（对标 javac / Java）

### 定位

| 轴 | 对标对象 | 成功标准 |
|----|----------|----------|
| **csgc → javac** | 同源程序生成可被 csgv（最好也能被 HotSpot）加载的 class | 语言能力 + 诊断 + 常量池/属性形态接近 |
| **csgv → java/JVM** | 执行 csgc 产物；逐步扩大「能跑 javac 产物」 | 指令语义、类加载、异常、对象模型对齐 JVMS 子集 |

HotSpot 级性能、完整 JDK、完整校验器、完整并发内存模型**不作为终点**。

### 现状

已有：类/继承/接口/虚分派、`long`/`float`/`double`、一至三维（矩形+锯齿）数组（含 `Object[]`/类数组与协变）、字符串拼接（`makeConcatWithConstants`）、`instanceof`/`checkcast`、try/catch/finally（永久简化）、`synchronized`（单线程可重入）、重载 / for-each（数组）/ assert / varargs / enum 半步、StackMap、教学双亲委派（Bootstrap+App）与 Prepare/Initialize 拆分、最小 `java/lang/Object` 桩、**`package` 声明 + JLS 简化版名称解析**、**`java/lang/*` 异常层次进 Bootstrap**、**lambda 与方法引用**（`LambdaMetafactory` + 运行时合成代理类）、**native 机制与 `System`/`PrintStream` 类文件化**（原生注册表代替 JNI）、**`String` 第一阶段对象化**（`char[] value` + `length`/`equals`/`hashCode`/`charAt`）、**标量 `char` 编译链**、**`byte/short/char` 数值宽化、常量窄化赋值、复合赋值与调用实参边界**、**基本类型 varargs**、**三元表达式数值提升、分支降级、包装/原始混合与双包装 lub 转换**、**构造器参数分支的 `uninitialized@NEW` StackMap 帧与 `<init>` 别名初始化**、**嵌套调用三元目标传播与引用汇合统一补型**、**StackMap 公共类/接口合并**、**显式包装装箱/拆箱 cast、兄弟包装不可转换检查与 JLS 组合边界**、**`++/--` 前缀后缀与字段/数组更新**、**整数/`long`/`boolean` 常量变量与 `switch` 常量标签**、**实例方法空接收者 NPE 异常化**、**Java 语法完整性：`do-while`、`continue`、带标签 `break`/`continue`/块、单语句体、multi-catch、try-with-resources（含 Java 9 资源变量复用与关闭优先级）与 `throws`/受检异常传播检查（含外部 classfile `Exceptions` 属性）**。

长期可不做满：产品级 GC、完整 JIT 优化（当前只做 x86_64 基线 CSIT）、模块系统、完整反射/Unsafe、全量 `java.*`、完整字节码验证器、`jsr`/`ret` 遗产路径。

**Symbol/Symtab 符号层**（对标 javac `Names`/`Symbol`/`Symtab`/`Enter`，详见 [`docs/javac-vs-csgc-arch.md`](docs/javac-vs-csgc-arch.md) 附二）：全局驻留名池、模块类 Enter 入表（名称解析 O(1)）、外部类懒加载缓存（每个 class 文件至多读盘+解析一次）、sema 类表索引哈希化、`type_decls` 共享类型表（替代每类全量深拷贝）。1600 类合成模块实测：名称解析 10×、整体 2.24×，缩放从近平方降到近线性。

**CSIT 基线 JIT（Windows x86_64 / MS x64 ABI）**：csgv 在解释器循环头部统计方法热度，达到阈值（默认 64，可用 `CSG_CSIT_THRESHOLD` 调整）后把字节码直接编译为原生机器码并挂到 `MethodInfo.csit_meta`，后续进入该方法时优先执行原生代码。已覆盖数组/栈操作、整数/`long`/浮点算术与类型转换、比较与分支/`tableswitch`/`lookupswitch`、字段与静态字段、`invokevirtual`/`invokespecial`/`invokestatic`/`invokeinterface`/`invokedynamic`、对象/数组创建、`checkcast`/`instanceof`、类初始化检查与常用 `String` 内建；遇未覆盖指令、未解析常量池项或异常/同步等复杂路径时通过 deopt 桩回到解释器并保持 `pc/sp` 一致。原生代码由 `VirtualAlloc` 4MB 分块管理，支持原生嵌套驱动子帧；`CSG_CSIT=0` 关闭 JIT，`CSG_CSIT_STATS=1` 输出 `[csit]` 编译/进入/回退统计。`tests/csit.ps1` 以解释器为参照做差分与热循环基准回归。

**CSIT 调用点优化（直呼 / 内联退帧 / 零帧内联）**：`invokestatic`/`invokespecial`/`invokevirtual`/`invokeinterface` 在编译期可判定目标已解析成单态时，直接发射「机器码内建被调方帧 + `call` 被调方入口 + 内联退帧」的调用序列，不再经过 `csit_rt_invoke*` 存根；任一条运行期守卫（未编译、类未初始化、栈上实参类型不符、复用槽容量不足、同步方法等）不成立就跳回原存根路径，语义完全一致。`invokeinterface` 的单态去虚拟化与 `invokevirtual` 同构：守卫 `kind==3`、接收者 `inst_class==ic_recv`，目标取 `ic_m`/`ic_decl`，零帧内联也按 `ic_m` 展开（默认方法的 `ic_decl` 是接口，其 `init_state` 可能保持 NONE，因此不要求它已完成初始化，与存根快路径一致）。虚调用与接口调用的直呼守卫全部在运行期从 `CpMethodRes` 读取，编译期只要求实参槽数已知（从常量池描述符解析），所以即使调用点在被编译时尚未解析（`state==0`、`ic_recv==NULL`），发射的直呼序列在运行期解析后仍能命中，不会永久停留在存根上。被调方 `ireturn`/`return` 亦改为在机器码内退帧（`CSIT_RET_RET`，直接唤醒调用方栈顶继续执行）。对「参数全 `int`、无异常表、控制流是直线、只含 `iload`/`istore`/常量/`iadd isub imul iand ior ixor ishl ishr iushr`（常量移位）/`ireturn`」的极小静态方法，进一步做零帧内联：把方法体直接展开成调用点上的算术指令，连帧都不建。统计行新增 `inl=` 记录已展开的零帧内联站点数、`si=` 记录仍走存根的 `invokeinterface` 次数；`CSG_CSIT_DIRECT=0` 关闭调用点直呼与内联（保留原存根路径，用于 A/B 对照）。调用点直呼/特化展开受代码预算约束：`CSG_CSIT_SITE_BUDGET`（单站点展开字节上限，默认 2048）、`CSG_CSIT_METHOD_BUDGET`（单方法累计展开上限，默认 4096）、`CSG_CSIT_METHOD_CAP`（单方法总原生字节软上限，达到后后续站点不再展开，默认 32768），超限站点整段回滚只保留轻量存根；trivial 微方法内联只守编译期目标的指针并展开该一种 `trivial_kind`（不再每站展开全部分派），未特化的 `java/lang/String` 虚调用不再发射必然落存根的直呼守卫链。

**JIT 间原生调用约定（CSG_CSIT_NATIVE，默认开启）**：直呼序列升级为真正的原生调用约定——参数与返回值走寄存器、被调方栈帧直接落在机器栈上。每个已编译方法带双入口：桥接入口（调度层 C ABI `fn(vm, f, resume_rip, preempt_on)`，供解释器/deopt 恢复用）与原生入口（JIT→JIT 直呼）。原生约定：常驻寄存器沿用 `RBX=vm`、`R12=Frame*`、`R13/R14/R15=locals/栈基址/sp`、`RDI=stack_cap`、`RSI=回边预算`，新增 `RBP` 为真机器栈帧指针（两种序言压栈次序完全一致：`rbx,rsi,rdi,r12,r13,r14,r15` 紧随 `rbp`，供栈遍历按固定槽位外推）；`vm` 不重复传参（进入时 `RBX` 已等于 vm），`preempt_on` 经 `R11D` 传入；形参按「位置」分配——pos<4 时整型类（含 `this`、`J`）取 `RCX/RDX/R8/R9`、浮点类（`F/D`）取 `XMM0..3`，pos≥4 由调用方按位置逆序压 8 字节机器栈、被调方从 `[RBP+16+8*(pos-4)]` 读取；两侧用同一条 Methodref 描述符解析，映射天然一致。被调方序言在自己机器栈帧上分配 `Frame 头（内嵌，R12 指向它）+ locals + 操作数栈`，把寄存器实参落进 locals（long/double 补 `VAL_TOP` 槽）、尾部清零，随后共享方法体。返回值走寄存器：`I/J/引用→RAX`、`F/D→XMM0`；`R10D` 是状态字（0=正常，2=areturn null，1=整条原生链已物化需逐帧透传退帧，3=致命）。**需要栈信息时（异常分派 / deopt / 抢占 / 压解释帧）按返回地址查表还原**：每个已编译方法在 `CsitMethod` 单块尾部带 `CsitCallSite` 表（`call` 后的返回地址偏移 → 该 invoke 的 `bc_pc` 与调用方恢复点 `next_pc`），全局代码块范围表用二分定位所属方法；机器栈各帧的 `[rbp+8]` 返回地址查该表，配合 `[rbp-32]` 保存的调用方 `Frame*`，即可把整条原生链从外向内物化进 `vm->frames`（拷贝内嵌头的元信息与 locals/栈槽，`caller_at` 取调用本帧的调用点、恢复点取本帧外发调用点的 `next_pc`），随后逐帧透传退帧交回调度层，语义与解释路径一致。解释/桥接帧与原生帧可以任意混叠：物化只处理原生机器帧，遇到桥接帧（其 pc/sp 已在 call 前落盘）即止。`Frame` 相应新增 `native_msf`（非零=机器栈内嵌头）与 `preempt` 快照字段；所有 `csit_rt_invoke*`/`csit_rt_invokedynamic` 存根与 `csit_rt_aastore` 的投递路径在原生帧上先物化再回解释器重执行；机器栈水位线 `Vm.csit_stack_floor`（`GetCurrentThreadStackLimits`，主线程 run 启动时设置、Java 线程每次获得 VM 锁时刷新）防止全 JIT 化的深层 Java 递归打穿 OS 栈，不满足即回退存根走 `FRAME_CAP` 溢出报错。统计行新增 `nat=`（已发射原生直呼站点数）与 `nbail=`（原生链查表物化次数）；`CSG_CSIT_NATIVE=0` 关闭回到桥接直呼（A/B 对照）。实测 `tests` 手工夹具覆盖：int/long/float/double/引用参数（含 pos≥4 的机器栈传参）、`this`+5 参实例方法、接口/虚调用、`areturn null`、字符串拼接（`invokedynamic` 在原生帧上物化回解释）、30 层原生递归链抛异常由顶层 catch（异常穿整条物化链逐帧弹出）。已知边界：逐层 `catch { throw e; }` 转抛且异常构造器链穿过原生帧时仍有守卫误判，极端深链场景可先 `CSG_CSIT_NATIVE=0` 回退。

**CSIT 去虚拟化与一般方法内联**：`invokevirtual` 在调用点判定为单态时，除「直呼 + 内联退帧」外，还能把被调方字节码**整段编进调用方**。守卫链为：接收者槽是 `VAL_REF` → 对象存活（`heap_get` 直算）→ `kind==OBJ_INSTANCE` → `inst_class` 等于**编译期快照**的接收者类 → 该类已连接且 `init_state==CL_INIT_DONE` → `ic_m` 非空；通过后按寄存器展开方法体（`this` 与局部别名到寄存器、值栈留在寄存器、`getfield`/`putfield` 直读写本类 `int` 实例字段），不建帧、不 `call`、不进调度层。所有可能失败的守卫（含字段解析缓存与字段值类型检查）都发射在方法体之前，方法体一旦开始执行就不再失败，因此慢路径可以原样重放整个调用，语义完全一致。注意守卫比较的是编译期快照的接收者类，而不是运行期会变化的 `ic_recv`（同一常量池项可能被多个调用点共享、PIC 也会轮转），否则会把已内联的另一个方法体用到不匹配的接收者上（`tests/csit/VCallT.java` 的 `t2` 就是这个回归）。操作数栈地址计算同时从 `mov+shl+add(+add)` 改为两条 `lea`（先 `r14 + r15*8`，再 `+ r15*8 + disp` 凑出 16 倍步长），热循环里每条字节码少两条指令。
**CSIT 基本块融合编译（值驻留寄存器 / 守卫外提 / 影子寄存器）**：原先「一条字节码 → 一小段机器码」的发射方式，每条指令都要算一次栈槽地址、搬 16 字节 `Value`、做 `check_pop`/`check_push` 并留 deopt 点，循环本体因此比 C2 慢一个数量级。现在改为按**基本块**编译：从每个块起点尝试把整段「栈自洽」的直线代码（相对栈深自 0 出发、中途不为负、结束回到 0；不含调用/访存/可能抛异常的指令）融合成一个块，块内中间值全部驻留寄存器原地累积，`sp`（`r15`）全程不动，块内没有任何 deopt 点。局部变量仍以内存为准（读=加载、写=存回），因此不存在「寄存器副本 vs 内存槽」的别名歧义；`iinc` 直接 `add DWORD PTR [r13+slot*16+8], imm8`。入口守卫只做一次：对「读前未写」的槽检查 kind（int→`VAL_INT`；long→`VAL_LONG` 且 hi 槽 `VAL_TOP`），失败跳共享冷桩 `mov ecx,pc0; jmp L_deopt`；条件分支的目标若是块首（循环回边）或块外（出口），不当作终止指令而继续收集，于是 `for` 循环的「头 + 体」自然合成一个块。守卫/块体/冷桩分别发射到三个缓冲再拼接，只有最终接受才落进主缓冲。

在融合块之上还有两层：**回边不重复守卫**——块尾若是指回块首的回边，就把回边目标从「块首（含守卫）」改到「守卫之后」，守卫每轮只做一次（抢占预算检查 `sub esi,1; jg` 保留，其冷出口仍同步 `sp` 后回解释器）；**影子寄存器**——局部槽首次被读时，除加载进临时寄存器外再留一份副本在固定影子寄存器（`r9`/`r10`，最多 2 个槽），后续读直接寄存器间搬移、跨回边也不用重新加载，消除了「写内存 → 下一轮再读内存」的 store-to-load 依赖链。内存始终同步写，所以 deopt、抢占退出、解释器接管看到的局部变量永远是最新值，**不需要任何退出补写**；只读用途（比较、`i2l`）直接引用影子寄存器原件，省掉一次复制。`CSG_CSIT_BLOCK=0` 可关闭融合做 A/B。

本机实测（3~5 次取最好，`tests/csit/*.java`，`java` 数含约 93ms JVM 固定启动）：`LoopBench`（20M 次 `sum += (long)i*31L+7L`）从 379ms 降到 **105ms**，同一夹具 `java` 为 106ms；按 80M 迭代线性拟合扣除 80ms 进程固定开销后，循环本体从约 15.0 ns/迭代降到 **约 1.27 ns/迭代**（同机 HotSpot 约 0.58 ns/迭代）。调用类夹具基本不受影响（`CallBenchS` 393→390、`CallBenchV` 840、`CallBench` 1143，其热路径是调用点而非算术块）。差分夹具新增 `tests/csit/BlockT.java`，覆盖立即数在左/右的加减乘、`&`/`|`/`^`、常量与变量计数移位、32 位溢出环绕、六种 `if_icmp`、`if/else` join、局部槽复用、超出 int32 的长整型立即数（乘数/掩码/被减数，必须先寄存器装载再运算）、以及除法/取余等不融合路径，逐行与 `java` 对齐。

剩余差距的构成已经不是访存延迟，而是每轮指令条数：融合后的循环是 13 条指令（守卫已外提），其中 `sum` 的 `mov rax,r10` / `add [sum],rax` / `mov r10,rax` 与 `i` 的 `add [i],1` / `add r9d,1` 是「内存为准」必须付的对称写。再往下压需要真寄存器分配（循环携带值只在退出路径写回、累加就地写影子寄存器、循环展开），属于比基本块更上一层的结构改造。

**对象模型瘦身（P1 第一阶段）**：实例字段槽由带 `kind` 标签的 16 字节 `ClValue` 改为无标签 8 字节 `uint64_t`，槽位类型统一由 `LoadedClass.inst_slot_kinds` 决定，引用槽用 `0xFFFFFFFF` 表示 null；`Obj` 内嵌 4 个 `inline_slots`，实例槽不超过 4 个时与对象头一次分配（`init_instance_slots`、`object_clone` 与 CSIT `new` 内联快路径均已接入），超过 4 槽才从 arena 分配。**直接引用堆**：删除分块句柄表，改为预留连续虚拟地址（约 30M 对象），句柄即连续对象下标，`heap_get/heap_at` 直接 `heap_base + index*sizeof(Obj)` 返回 `Obj*`；对象堆按 4MB 懒提交。CSIT 的 `heap_get`、`new/newarray` 内联 bump 分配同步改用 `heap_base + index*sizeof(Obj)`（`heap_used` 计数对象下标，`heap_committed` 为已提交对象容量）。

**启动测量（阶段 0）**：`scripts/measure-pig-startup.ps1 -Kind java|csgv [-RunId n] [-CsitOff] [-CsitStats] [-ResultFile ...]` 统一测量 pig4cloud 启动并输出 JSON（`wallMs`/`totalMs`、Spring 启动里程碑、端口监听、CSIT 统计等）。CSIT 统计在原有字段后新增 `attempts`/`compile_ms`/`avg_compile_ms`/`max_compile_ms`/`wall_ms`；设置 `CSG_CSIT_STATS_MS` 后由后台线程周期写入 `CSG_CSIT_STATS_OUT`（正常结束仍写一条 `tag=exit`）。`scripts/pig-run.ps1` 同步支持 `-CsitStats`。

**类路径归档索引缓存（阶段 1）**：首次索引 jar/jmod 后，把归档中央目录索引（class/resource 条目、`zip_base`、`is_boot`）以 v3 紧凑格式（相邻条目名称前缀压缩 + FNV-64 校验）写入 `CSG_CP_CACHE_DIR`（默认 `TEMP`/`TMP`/`TMPDIR`）。后续相同 classpath 启动只校验每个归档的 size/mtime/ctime/inode 并顺序读取缓存，不再逐个打开 327+71 个归档；缓存命中时归档在首次取类/资源时才 `mmap`（加锁避免 Java 线程并发重复映射）。任一归档变化、缓存损坏/截断都会自动回退全量索引并以临时文件原子替换缓存。`CSG_CP_CACHE=0` 关闭；`CSG_CP_SLOW=1` 在 stderr 输出 class-index 各阶段耗时（cache hit/miss、roots、write、hash）。

**类加载与字符串热路径（阶段 2）**：`LoadedClass` 增加 `is_string_class` 标记，`string_is_real`/`string_raw_bytes` 不再重复 `strcmp` 类名；`cf_utf8` 改为头文件内联减少解释器/类加载调用开销。`java/lang/String` 的 `value`/`coder`/`hash` 槽布局一次解析后缓存，原生字符串方法与 `string_virtual_builtin` 复用缓存布局；`String.hashCode()` 把计算结果写回 Java `hash` 字段（UTF16 按 code unit 计算），同一字符串重复哈希不再从头扫描。`equals`/`endsWith`/`indexOf(String)` 的 Latin1 原始 `byte[]` 路径改用 `memcmp`，`startsWith`/`indexOf(int)` 增加零解码 Latin1 快路径；`string_static_builtin` 按 owner 预分类并按位聚合 `hasNegatives`。解释器与 CSIT 运行时的 `checkcast`/`instanceof` 优先复用 `CpClassRes.lc->name`，避免每次执行都查常量池 UTF8；字符串/类对象驻留表在一次查找/插入间复用预计算的 FNV 哈希。

**VM / CSIT 运行时热路径（阶段 3）**：`Vm.active_ts` 缓存当前持锁线程的 `CsgvThreadState`，CSIT 热路径读取异常派发序列号、最近处理器下标与原生调用嵌套深度（`csit_depth`）不再走 Cygwin emutls/TLS 调用；`csit_drive_pushed_frame` 内联入口解析（`entry_off` 检查与 `off==0` 回退计数），子帧 `pc==0` 的常规入口直接跳过入口表查找，首次进入不再重复校验方法元数据。`frame_begin_call` 改为显式初始化字段并用 `memcpy` 一次性搬运参数；`frame_cache_take` 直接填充目标 `Frame*`，调用点复用 `vm->frames[frame_count]` 原地建帧并在 `ACC_SYNCHRONIZED` 时才调用 `frame_enter_sync`；`frame_pop` 仅在存在同步锁时离开同步并内联槽块归还。`CpMethodRes` 将 `state/kind/argc/fast_tag` 与单态内联缓存集中到前 48 字节，减少每次 `invoke*` 的缓存行触碰；`heap_get`/`heap_at` 与异常序列辅助函数强制内联。阶段 3 基线 run 301 为 112.3s，优化后 run 403/404 为 86.9s/86.0s（约 -23%，含环境噪声）；`tests/csit.ps1`、`tests/smoke.ps1`、`tests/test.ps1`、`tests/p1-parse.ps1` 全部通过。

**常量池/调用分派缓存（阶段 4）**：`CpMethodRes` 原先按常量池下标数组分配时每项约 256B（内嵌 7 项多态 PIC），缓存密度低；现将多态扩展移至懒分配的 `CpMethodPic`，热结构体缩至约 96B，单态调用不再触碰多态块，类释放时统一遍历释放扩展块。`LoadedClass` 新增 `is_inet_class` 预计算标记，CSIT 运行时、解释器与虚方法慢路径不再在每次热调用中 `strncmp("java/net/Inet")`。零帧微方法（空方法、常量返回、单字段 getter/setter）的字节码形态首次分析后缓存在 `MethodInfo.trivial_kind/trivial_slot`，后续调用直接按分类命中；`csit_drive_pushed_frame` 强制内联进各 `invoke*` 辅助入口。String 虚方法内建在调用点首次解析时按 `(owner,name,desc)` 归类为数字子操作 `CpMethodRes.sv_tag`，`string_virtual_builtin` 按编号直接分支，不再对 owner/name/desc 重复多轮 `strcmp`。阶段 3 结束提交 run 403/404 为 86.9s/86.0s，阶段 4 优化后 run 606/607 为 79.7s/79.2s（约 -8%）；`tests/csit.ps1`、`tests/smoke.ps1`、`tests/test.ps1`、`tests/p1-parse.ps1` 全部通过。

**对象分配与调用帧内存热路径（阶段 5）**：`heap_get` 直接按块表换算返回对象，不再为合法性读取随机对象的 `kind`；`Obj` 重排让实例/数组/字符串热字段集中在首个缓存行，`native_fd/native_aux/native_handle` 连续放置并由 `heap_alloc` 以两个 qword 一次性写入 `-1` sentinel；四个 `csit_rt_invoke*` 辅助仅在可能改变帧/异常状态的路径捕获 `fc/seq/cl`，纯 `CSIT_STAY` 快路径不再读取 `frame_count`、`vm_exc_dispatch_seq` 与 `pending_clinit_exc`；`frame_cache_store` 归还槽块时不再清零 `locals/stack/cap`。String 文本缓存、String 的紧凑 `byte[] value`、`newarray/anewarray` 元素缓冲及数组 `elem_cls` 改为 VM 分块 arena 分配并通过 `Obj.text_owned` 位标志免除逐对象 `free`；String 实例将 `value` 数组句柄与 coder 缓存到实例的 `length/cp_index` 槽位，`string_raw_bytes`/`string_value_array` 免去每次随机读取实例槽与 `heap_get`。`frame_begin_call` 参数搬运与局部槽清零改为内联 `Value` 循环/展开清零，`init_instance_slots` 改用内联 `ClValue` 拷贝，避开 Cygwin DLL 的 `memcpy`/`memset` 调用开销；帧槽容量分级改为无分支位比较。阶段 4 基线 run 706 为 79.0s，阶段 5 优化后 run 711/714 为 72.1s/71.6s（约 -9.5%）；`tests/csit.ps1`、`tests/smoke.ps1`、`tests/test.ps1`、`tests/p1-parse.ps1` 全部通过。

**虚调用慢路径分派缓存与异常序号直读（阶段 6）**：`virt_early_dispatch` 将 `Object.getClass/hashCode/equals/toString/clone`、反射对象注解族与其他反射方法、GTYPE 调用一次性分类，并把去向缓存到 `CpMethodRes.pad1`（2=Object、3=reflect_member、4=reflect_annot、5=GTYPE），后续同调用点直接跳到对应处理块，不再重复执行数百条 owner/name `strcmp` 链；缓存跳转带接收者类型守卫，避免 GTYPE/Proxy/Inet/空引用被错误路由。`virt_special_call` 对 `java/lang/Boolean` 仅保留 `booleanValue` 为特殊调用，使 `Boolean.equals` 等普通方法可进入单态 PIC。`vm_exc_dispatch_seq`/`vm_last_exc_handler_idx` 在主线程直接读取导出的全局序号，去掉每次的 `exc_dispatch_seq_get`/TLS 回退调用；`heap_alloc` 的 native `-1` 哨兵改为在堆块分配时整块顺序预置；`csit_rt_invokevirtual` 的 String 内建命中路径在无异常/帧变化时直接返回 `CSIT_STAY`，省去再次读取异常序号。阶段 5 基线 run 714 为 71.6s；阶段 6 优化后 run 719/721/722 为 70.2s/70.4s/71.2s（profile 口径 `vm_invokevirtual_slow` inclusive 样本 4478→3183，约 -29%）；`tests/csit.ps1`、`tests/smoke.ps1`、`tests/test.ps1`、`tests/p1-parse.ps1` 全部通过。

**四步启动性能优化（步骤 1–4）**：按「局部代码块 → 压缩 Value/栈操作 → VM 缓存与内建 → 分配器与 OS 外围」落地。
1. **局部代码块/调用点预算**：调用点直呼、零帧内联、String/VM 内建、trivial 分派统一受单站点/单方法/总方法代码预算约束，超限整段回滚只留轻量 C 存根；编译器对编译期已知目标的 trivial 微方法（含实例字段 setter `k=11`）发紧凑守卫直路，命中即零帧写回，目标变化直接回退共享存根；每个 trivial 站点只守编译期目标的一种 `trivial_kind`，不再展开全部分派。原生代码从最高 ~164MB 压回 ~68MB。
2. **编译期栈深与静态槽寻址**：新增字节码操作数栈槽深分析（`bc_depth_analyze`，long/double 占 2 槽，异常处理器入口深度 1，不支持指令保守放弃），每个 pc 处的栈深已知时省略 `check_pop`/`check_push` 的运行期边界检查与 deopt 分支，并把 `emit_stack_slot_addr` 从两条动态 LEA 降为一条 `r14 + 绝对槽偏移` 的静态 LEA；修正 `if_acmpeq`/`if_acmpne` 在栈深分析中误按 1 槽弹出导致的 Spring 启动栈错位（表现为解释器 `expected int value, got reference`），并修正 `istore/astore` 先改 `sp` 后取槽的次序问题。
3. **VM 侧缓存与内建**：`CpClassRes` 的 checkcast/instanceof 内联缓存扩展为 4 路多态（1 个主槽 + 3 个轮转扩展槽，互不挤占，解释器/CSIT 仍共享主槽快路径）；`class_is_subtype` 增加 16384 项直接映射的 `(实际类, 目标类)` 判定缓存，避免重复遍历父类链与接口图；`find_reflect_method` 增加 2048 项反射方法查找缓存，按 `(类, 方法名, 参数类型列表, public-only)` 直接命中声明类与方法下标；`make_field_obj`/`make_ctor_obj` 增加对象复用缓存，避免反射扫描反复分配 `Field`/`Constructor` 元对象；清理 `intern_class_obj` 热路径上的调试 `getenv` 查询。
4. **分配器与 OS 外围**：`Vm` 增加当前堆块基址缓存，`heap_alloc` 常规分配不再做除法、取模与块表二次访存；堆块由 `calloc` 整块清零改为 `malloc` 后仅在每次分配时清零当前 `Obj`，避免为未使用的 65536 槽尾部提前触发页错误与整块清零开销；`heap_release` 同步清理缓存字段。

本轮实测：pig4cloud 启动 `wallMs` 从步骤 1 后的约 58.1s 降到 **47.7s**（run 957：`tomcatInitializedMs=9541`、`tomcatStartedMs=47552`、`startedMs=47674`；run 956 为 60.9s，单次受系统负载影响有波动，但 Tomcat 初始化到启动阶段在 run 957 为 38.0s，较改前基线 48.8s 缩短约 10.8s，与 Java 15.8s 的差距从约 32.9s 收窄到约 22.2s）；`[csit]` 统计为 `native_kb≈67.9MB`、`compiled≈11831`、`deopts≈80975`，较旧基线 `native_kb≈80.3MB`、`deopts≈133759` 明显下降。`tests/csit.ps1` 11/11、`tests/smoke.ps1` 71/71 通过。

**StackMapTable 驱动的方法级类型化（类加载/首次执行期）**：`cf_read` 在 `Code` 属性中保留 `StackMapTable` 原始字节；新增 `src/vm/vm_verify.c` 实现轻量 Split Verifier：解析 same/same_locals_1_stack_item/chop/append/full_frame 等帧，按基本块入口帧做 kind/category（INT/FLOAT/LONG/DOUBLE/REF/NULL/TOP，long/double 占两槽）单遍线性传播，校验分支/switch/异常处理器目标帧与栈深度，拒绝 `jsr/ret`、旧版 class、缺帧分支、未覆盖字节码和非法帧并标记 `verify_state=-1`，调用方自动回退原有动态检查。验证结果按 `(pc, 槽)` 缓存为 `VmTypeMap`：CSIT 用其 `sdepth` 取代 `bc_depth_analyze`，并对静态类型已证明等于期望 kind 的槽删除 `emit_expect_kind` 运行期比较（`VAL_REF` 因可能为 null 仍保留守卫），本地/栈槽地址仍由 `emit_stack_slot_addr` 跟踪；解释器对验证通过的帧切换 `s_qtab_t` 免检查快路径（`pop/dup/iadd..ixor/iinc/if/if_icmp/ifnull` 去掉栈边界与 kind 守卫），未验证/回退方法继续使用原 `s_qtab`。同二进制 A/B：`CSG_CSIT_NO_VERIFY=1 CSG_NO_TYPED=1`（旧路径）run 1009 `wallMs=61406`、Tomcat 段 49.5s；启用类型化 run 1003/1004/1006 为 `49758/50104/47774ms`、Tomcat 段 39.0~40.3s（约 -18%~-22%）；同期 Java run 1005 为 `28244ms`、Tomcat 段 18.3s。`tests/csit.ps1` 11/11、`tests/smoke.ps1` 71/71、`tests/test.ps1` 338/338 通过。

**类链接期 vtable/itable + 固定字段槽位（P0）**：`LoadedClass` 首次链接时一次性完成父类/接口闭包解析、实例与静态字段绝对槽位计算（`inst_field_slot`/`static_field_slot`/`inst_total_slots`），并构建 vtable（继承父类表后按 `name+desc` 覆盖/追加本类实例方法）与 itable（接口闭包默认实现，类/父类方法优先），两者合并为一个 `VmDispatchSlot` 数组并用开放寻址哈希索引 `method_index` 提供 O(1) 方法选择；`select_impl` 直接命中链接表，未命中才回退旧解析路径处理抽象方法/默认方法冲突诊断。字段解析、对象槽初始化与 `getfield/putfield` 慢路径改用链接期固定槽位，不再每次重算 `instance_base + instance_slot_index`。`iface_resolve` 补齐 JVMS 5.4.3.4 第 3 步：接口自身与父接口都找不到时回退到 `java/lang/Object` 的 public 实例方法。`CpMethodRes` 调用点单态/PIC 缓存新增与 `ic_m` 配套的 CSIT 机器码入口指针 `ic_entry`（`CpMethodPic.entry[]` 同步维护），期望接收者类仍由 `ic_recv` 守卫；CSIT 普通单态虚/接口调用新增紧凑直路：只做一次 `接收者实际类 == ic_recv` 比较，随后直接按 `ic_entry` 调机器码入口，任何不满足（未编译目标、非实例/伪对象、Inet、同步/native/抽象方法、类未初始化等）统一跳到共享 C 存根，原有复杂直路保留给 String/Object 内建、trivial 内联和慢路径重编译场景。`class_is_subtype` 的 16384 项全局直映缓存降级为 512 项（约 12KB）冷路径缓存，并优先短路 `sub == sup`。同机 A/B（同一源码树临时切回 246d747 构建基线）：基线 run 1016 `wallMs=52000ms`、Tomcat 段 41.4s；P0 链接表 run 1017 `wallMs=46903ms`、Tomcat 段 37.2s；加入紧凑虚调用直路后 run 1019 `wallMs=44783ms`、Tomcat 段 36.2s（累计约 -13.9%）；同期 Java run 1018 `wallMs=22162ms`、Tomcat 段 14.6s。`tests/csit.ps1` 11/11、`tests/smoke.ps1` 71/71、`tests/test.ps1` 338/338 通过。

**CSIT 分配、switch 跳转表与共享慢调用桩（P0）**：`new`/`newarray` 在机器码内联 bump-pointer 快路径：`new` 直接推进 `heap_count`、清零对象并写 `inst_class/slot_count`，实例槽从 arena 线性分配并拷贝 `inst_slot_proto`；`newarray` 按 VM 统一 int32 槽/64 位槽布局从 arena 分配并清零元素缓冲，任一容量/类型/初始化检查不满足即跳回 C 辅助慢路径。`tableswitch`/`lookupswitch` 改为内联跳转表/LUT 二分查找，表项以相对表基址的 32 位偏移回填到各字节码目标原生入口；非法表仍回退 `csit_rt_tableswitch/lookupswitch`。所有 `emit_call_stay_helper` 站点收敛为仅准备 `r8/r9` 与函数指针后 `call` 方法级共享 out-of-line 桩（`FIX_STAY_STUB`），由桩统一写 `sp`、设置 `rcx/rdx`、调用 C 辅助函数、处理非零退出与重载 `sp`。新增机器码 deopt 原因统计：站点在 `rdx` 携带原因桶（栈/kind/堆等），默认按 `f->pc` 的字节码 opcode 归类，`CSG_CSIT_STATS=1` 在 `[csit-deopt]` 行输出 Top 项；一次 pig 启动窗口（`deopts=81469`，退出窗口 877 次）Top 为 `athrow` 32.3%、`getfield` 18.7%、`getstatic` 14.3%、`ldc` 11.9%、`ldc_w` 10.1%、`putstatic` 10.0%、`putfield` 2.7%，均为单条回退解释器的冷路径。回归：`tests/csit.ps1` 11/11、`tests/smoke.ps1` 71/71、`tests/test.ps1` 338/338。启动对比（本机无 DB，`-SkipDbCheck`）：csgv run 1021 `wallMs=51288ms`（Tomcat 段 40.7s，native_kb=72.4MB，compiled=11851）；Java run 1022 `wallMs=27886ms`（Tomcat 段 17.4s）。


**启动期 I/O、C 慢路径、JIT 内联与反射索引优化（五组方向）**：
1. **文件 I/O 与打印刷新**：`scan_class_files`（Spring `classpath*:` 资源扫描）和 `r3_scan_dir`（注解路由扫描）改用 Win32 `FindFirstFileExA` 一次取齐目录项与属性，去掉 Cygwin `opendir/readdir` 加逐条 `stat`；`PrintStream` 的 `print`/`write` 不再每次强制 `fflush`，仅 `println` 与显式 `flush()` 刷出，避免一行日志多次 `NtWriteFile`，同时保留启动检测依赖的按行落盘。
2. **C 慢路径字符串/描述符**：`desc_skip_type`/`desc_ret_type`/`desc_arg_slots` 改为内联扫描与 `switch`，去掉 `strchr`/`strlen` DLL 调用；`csg_well_known_id` 预存类名长度，先比长度与第 6 个字符再内联逐字节比较，去掉循环内 `strlen`/`memcmp`；`class_assignable_from` 的身份比较改用内联 `csg_streq`；`vm_invokevirtual_slow`/`vm_invokeinterface_slow` 在完整特判链未命中后记住 `state=2` 调用点的接收者实际类（`pad1=6` + `ic_recv` 守卫），后续同接收者类直接进入通用链接解析，跳过整条 owner/name `strcmp` 链，不同接收者类仍走完整链。
3. **JIT 高频操作内联**：`checkcast`/`instanceof` 在机器码中内联单态 IC 快路径（`OBJ_INSTANCE` + `CpClassRes.sub_ready/sub_recv/sub_result`），`null` 的 `instanceof` 直接写 0、`checkcast` 直接通过，IC miss 或非普通实例才回到 `csit_rt_checkcast`/`csit_rt_instanceof`；保留既有 String 内建与直呼预算。`ConcurrentHashMap.get` 等热点方法因类型检查不再每次走 C 辅助函数而受益。
4. **反射元数据索引**：`ClassReflCache` 追加每类方法名 FNV 哈希桶索引（`methods` 链式桶），`find_method_in_single_lc` 只遍历同名哈希候选；`find_reflect_method` 查找缓存扩到 8192 项并同时缓存失败结果（负缓存），避免 Spring 反射扫描中大量唯一组合 miss 反复线性遍历类层次。
5. **解释器残留评估**：实测把 `CSG_CSIT_THRESHOLD` 默认值从 64 降到 24 会使编译方法数从约 11839 增至 15929、原生代码从约 68.8MB 增至约 87.4MB、deopt 从约 8.1 万增至 9.9 万，启动反而从 48.7s 变慢到 50.7s，因此保留阈值 64，不为 3.8% 的解释器时间付出更大的编译/指令缓存代价。

本轮实测：pig4cloud 启动 run 961/962 为 **50.3s / 48.7s**（run 962：`tomcatInitializedMs=8684`、`tomcatStartedMs=47801`、`startedMs=48657`，Tomcat 阶段 39.1s；`[csit] native_kb≈68.8MB`、`compiled=11839`、`deopts=80969`），较上一轮 run 959 的 55.9s 缩短约 7.2s；同机早期 Java 基线 run 958 为 25.3s，比值约 1.9×。`tests/csit.ps1` 11/11、`tests/smoke.ps1` 71/71、`tests/test.ps1` 338/338 全部通过。

**虚调用慢路径收敛与 String 接收者 Object 方法快路径**：`virt_fast_builtin` 补齐 `Object.hashCode()` / `Object.equals()` 对 String 接收者的快路径，直接复用 `string_virtual_builtin` 的 `String.hashCode()` / `String.equals(Object)` 内建；`equals` 身份比较仅覆盖 String、未覆写 `equals` 的普通实例、Class 与数组，GTYPE/Proxy/Inet 及其他轻量对象保留原慢路径的专门分派（调试确认 GTYPE 被身份快路径误判会放大 Spring `ResolvableType` 比较及后续调用量）。为 `state=2` / `fast_tag != 0` 调用点启用独立的 `ic_generic_recv/ic_generic_ready` 守卫，并前移到常量池字符串解码与 `desc_arg_slots` 之前，命中后直接进入通用链接解析；接口慢路径增加 `System$Logger`、management/MXBean 分支的预计算 tag 与 owner 负缓存位，避免每次慢路径重复 `strcmp/strncmp`。同机负载波动较大，run 989 为 **49.8s**（`tomcatInitializedMs=10268`、`tomcatStartedMs=49619`、`sv≈73.9M`、`si≈23.3M`）；profile 显示 `vm_invokeinterface_slow` 的 management `strncmp` 热点与 `strstr(owner, "objenesis")` 热点被消除。`tests/csit.ps1` 11/11、`tests/smoke.ps1` 71/71、`tests/test.ps1` 338/338 全部通过。

### 分层

```mermaid
flowchart TB
  subgraph L0 [L0 巩固]
    A[语义差异收敛]
    B[测试与 opcodes 契约]
  end
  subgraph L1 [L1 语言对齐 javac]
    C[类型与数组协变]
    D[语法糖与成员]
    E[并发语法 synchronized]
  end
  subgraph L2 [L2 运行时对齐 JVM]
    F[类加载链接准备]
    G[帧与容量按 Code 属性]
    H[监控与线程模型子集]
  end
  subgraph L3 [L3 现代 Java / javac 互通]
    I[Lambda 与方法引用]
    J[更多 indy / 引导方法]
    K[record sealed 等选修]
  end
  subgraph L4 [L4 系统课选修]
    M[GC]
    N[wide / 超大方法]
    O[校验器加强]
  end
  L0 --> L1 --> L2 --> L3
  L2 --> L4
```

#### L0 — 巩固（已完成）

- 以 `docs/opcodes.md` + 回归用例为契约。
- 已知差异已定稿（见上文「已知语义差异」）。
- smoke 已固定：`make smoke` → javac→csgv；有 JDK 时另跑 csgc→java（`-Xverify:all`）。

#### L1 — csgc 对标 javac（语言）（教学子集已完成）

**已完成：**

1. **类型补洞**：数组协变、`Object[]` / 本单元 `T[]`/`T[][]`（含 `String[]` 互通）。
2. **成员与语法糖**：重载收口；`enum` 半步；`assert`（始终检查）；可变参数；`for-each`（仅数组）。
3. **`synchronized`**：语句块 → `monitorenter`/`monitorexit`；方法 → `ACC_SYNCHRONIZED`；csgv 单线程可重入（含异常释放锁）。
4. **异常收口**：`finally` **永久简化**（禁止 return/break 穿过），已写入本文与 opcodes。

**后置（本轮明确不做）：** 内部类、匿名类、包装类缓存与完整 `Number` 数值 API、generics、annotation、module、record、sealed、pattern switch。（multi-catch、try-with-resources 与 `throws`/受检异常基础已完成。）

#### L2 — csgv 对标 JVM（运行时）

**L2a（已完成）— 类加载与库边界**

1. **双亲委派**：Bootstrap → Application；`java/*` 只由 Bootstrap 定义，App 从不从 `-cp` 加载引导名。
2. **生命周期**：Load → Prepare（静态默认值）→ Initialize（先超类再 `<clinit>`）；解析仍懒。
3. **Bootstrap 内容**：引导根目录下的类都可加载——`java/lang/*` 异常层次（`Throwable`/`Exception`/`RuntimeException` 及各运行时异常，源码在 [`rt/java/lang/`](rt/java/lang/)）、`java/lang/String`、`java/lang` 下八个最小包装类及其 `Number`/`Serializable` 公共层次、`java/lang/System`、`java/io/PrintStream`、`java/io/Serializable`、`IndexOutOfBoundsException`/`StringIndexOutOfBoundsException` 已是真类文件；`java/lang/Object` 仍由 VM 合成（源码文档见 `rt/bootstrap/`），不落磁盘。`String` 第一阶段为 `char[] value` 真实实例，但 API 仍是教学子集。
4. **库边界**：不链真实 JDK / `rt.jar`。引导根：`CSG_BOOTSTRAP` 或 `build/rt/bootstrap`；编译期 csgc 把 `CSG_BOOTSTRAP` 拼在 `-cp` 前面查父类与成员。

**L2b（已完成）— 按方法建帧**

- 每帧操作数栈 / 局部变量表按 Code 属性的 `max_stack` / `max_locals` 动态分配（不再固定 256）。
- 退帧释放槽位；顺带修正 csgc 对 `long[]`/`double[]` 元素与 varargs 打包的 `max_stack` 估算。
- `wide` / 超长跳转仍后置。

**L2 后置**

3. **对象与数组（L2c，已完成）**：三维矩形/锯齿数组（`multianewarray` dims≤3）。
4. **并发子集（L2d）**：单线程 synchronized 之上再谈多线程；不做完整 JMM。
5. **异常层次进 `java/lang/*`（已完成，S1）**：`Throwable`/`Exception`/`RuntimeException` 与各运行时异常是 Bootstrap 里的真类，javac 的 try/catch 产物可在 csgv 上正常捕获；前置的 `package` 声明 + 名称解析也已完成。
6. **`System` / `PrintStream` 类文件化（已完成，S2）**：`native` 修饰符 + csgv 的原生方法注册表落地后，`System.out`/`err` 变成真正的静态字段、打印变成真正的 `invokevirtual java/io/PrintStream.println(...)`，VM 里两处 `println` 特判已删除。
7. **`String` 对象化第一阶段（已完成，S3）**：字符串常量与拼接结果不再是无类的 VM 内建 `OBJ_STRING`，而是带 `char[] value` 字段的 `java/lang/String` 实例；`length`/`equals`/`hashCode` 已接入 native 注册表。完整 String API 与构造器仍后置。
8. **调用空指针语义补丁（已完成）**：`invokevirtual`/`invokespecial`/`invokeinterface` 的 `null` 接收者统一抛出 Bootstrap `NullPointerException`，可被同帧或上层异常表捕获；不再以 VM 致命空引用错误结束。
9. **S3b 第一刀（已完成）**：补齐标量 `char` 字面量、`C` 描述符、局部/参数/返回/字段链路与 `PrintStream.println(char)`，并实现 `String.charAt(int)` 及 `StringIndexOutOfBoundsException`。
10. **数值转换与 char 收尾（已完成）**：补齐标量 `byte/short`、混合数值提升、宽化与显式窄化 cast、`char` 拼接和 `B/S/C` 数组元素精确类型；同时修正 StackMapTable 中 `long/double` 验证类型条目的压缩编码。
11. **转换语义收口（已完成）**：普通赋值改为仅允许可表示的编译期常量隐式窄化；支持 `op=` 复合赋值并自动补结果转换；方法/构造器/varargs 实参按调用上下文只做宽化，补齐基本类型 varargs 与数组复合赋值的 StackMap 覆盖。
12. **三元表达式（已完成）**：补齐 `cond ? a : b` 的 parser/AST/sema/IR/codegen 链路，支持数值提升、宽化转换、布尔与简单引用分支、包装/原始混合拆箱、引用结果装箱、嵌套表达式及常量三元赋值窄化；分支生成 `ifeq/goto` 并由 StackMap 抽象解释器计算合并帧。
13. **自增自减（已完成）**：补齐 `++/--` 的前缀/后缀语法、左值与 final/数值语义检查、IR 节点和字节码序列；覆盖局部变量、静态/实例字段、一维数组元素、方法实参、赋值 RHS 与 `for` 更新表达式。
14. **S3g 常量变量折叠（已完成）**：记录 `final` 局部与 `static final` 字段的整数/字符/`long`/`boolean` 编译期值，并按需求值、缓存和拦截循环引用；整数常量可用于 `byte/short/char` 隐式窄化，布尔常量可进入三元条件，`switch` 标签支持常量名、静态字段名与常量算术表达式。运行期值、非 final、实例字段、浮点和 `String` 不折叠。
15. **S3h String 查询 API 第一刀（已完成）**：支持 `substring(int)`、`substring(int,int)`、`indexOf(int)`、`indexOf(int,int)` 与 `concat(String)`；派生字符串复制 `char[]` 并维护 VM 文本缓存，覆盖空串、起始下标钳制、越界异常和 `concat(null)` 的 NPE。

#### L3 — 现代 Java / javac 深互通

1. **indy 第二阶段（M4 已完成）**：`LambdaMetafactory.metafactory`（lambda / 方法引用）——csgc 产出标准 `invokedynamic`，csgv 在链接期合成代理类并转发到目标方法。
   - 支持：无捕获/捕获局部变量/捕获 `this`、表达式体/块体、静态/绑定实例/未绑定实例方法引用、本地与外部类构造器引用；方法引用目标可以是 classpath 上的外部类或外部接口（接口实例方法使用 `REF_invokeInterface`，构造器使用 `REF_newInvokeSpecial`），并检查外部方法访问权限及绑定静态方法误用。
   - 外部泛型函数式接口可作为 lambda/方法引用目标；捕获形参按上界做教学化推断，返回类型按接口类型实参替换，方法引用实现形参按逆变、返回值按协变匹配。class 文件引导参数区分擦除 `samMethodType` 与特化 `instantiatedMethodType`，lambda 合成实现方法使用特化形参/返回描述符；csgv 自有代理在调用窄实现句柄前插入 `checkcast`，返回类型在原始值与包装引用间不一致时补 `valueOf` 或 `checkcast + xxxValue()`，外层泛型方法返回引用类型时由调用点补 `checkcast`。
   - 限制：完整 JLS 捕获转换、显式 lambda 形参与捕获身份一致化、多返回分支的完整 lub、两侧均为包装类型的数值条件合并、显式包装 cast 等边角转换、类层次桥接方法自动生成仍未实现；外部构造器引用暂不支持 varargs 适配与泛型构造器推断，`altMetafactory`、序列化与完整方法引用适配暂不支持；捕获局部须 effectively final。
2. **常量（已完成）**：`ldc` 支持 `Class` / `MethodType` / `MethodHandle`；csgv Prepare 应用 javac `ConstantValue`；csgc 支持 `T.class`（基本类型走 `Wrapper.TYPE`）。
3. **选修**：record / sealed / switch 模式。

#### L4 — 系统课选修

| 项 | 建议 |
|----|------|
| GC | 标记清除或复制，先单线程 STW |
| 校验加强 | 在现有 StackMap 上扩类型格 |
| JNI | 保持内建即可 |
| JIT | 基线已做：x86_64 热方法 CSIT（见下）；调用点直呼、内联退帧、极小静态方法零帧内联、去虚拟化后的一般方法内联、基本块融合编译（值驻留寄存器 + 守卫外提 + 影子寄存器）已做；真寄存器分配、循环展开、OSR 等优化待后续 |
| 调试属性 | `LineNumberTable` / `LocalVariableTable` 便于教学 |

### 里程碑

| 里程碑 | 主题 | 状态 |
|--------|------|------|
| **M1**（原 M1+M2 教学子集） | 数组协变、糖、`synchronized`、finally 永久简化 | **已完成** |
| **L2a / M3** | 双亲委派、Prepare/Initialize、Object 桩 | **已完成** |
| **L2b** | 按 `max_stack`/`max_locals` 建帧 | **已完成** |
| **L2c** | 三维数组（矩形+锯齿，`multianewarray`≤3） | **已完成** |
| **M4** | Lambda：脱糖或 indy + `LambdaMetafactory` | **已完成**（`metafactory` 子集） |
| **S1** | `package` 声明 + 名称解析；`java/lang/*` 异常层次进 Bootstrap | **已完成** |
| **S2** | native 机制（`ACC_NATIVE` + 原生注册表）+ `System`/`PrintStream` 类文件化 | **已完成** |
| **S3a** | `String` 对象化第一阶段：`char[] value` + `length`/`equals`/`hashCode` | **已完成** |
| **S3b-char** | 标量 `char` 编译链 + `String.charAt` | **已完成**；其余 String API 待后续切片 |
| **S3c-convert** | `byte/short/char` 收尾、数值宽化/窄化 cast、混合提升与 StackMap 修正 | **已完成** |
| **S3d-convert-semantics** | 常量窄化赋值、复合赋值、调用/varargs 适配边界、基本类型 varargs 回归 | **已完成** |
| **S3e-ternary** | 三元表达式 AST、数值提升、分支 codegen、常量窄化与双轨回归 | **已完成**；完整 poly/lub/装箱推断待后续 |
| **S3f-incdec** | `++/--` 前缀后缀、字段/数组左值、类型截断、StackMap 与双轨回归 | **已完成** |
| **S3g-const-var** | final 局部与 static final 整数/`long`/`boolean` 字段常量求值、窄化赋值、switch 常量标签和双轨回归 | **已完成**；`String`/浮点常量与 long/enum/String switch 待后续 |
| **S3h-string-api** | `substring`、`indexOf`、`concat` 与对应异常语义 | **已完成**；构造器、`valueOf`、`intern`、正则与 `StringBuilder` 待后续 |
| **S4a-import** | `import` 解析（单类型 + 按需导入）、导入表与名称解析、合法性诊断与回归 | **已完成**；`import static` 与嵌套类导入待后续 |
| **S4b-ext-method** | 外部类实例/静态成员方法调用解析：super/父接口链查找、按实参选重载、static/访问检查、varargs 打包，String 方法统一走该路径 | **已完成**；泛型类型推断与完整桥方法选择待后续 |
| **S4c-ext-ctor-field** | 外部构造器重载/实参/访问检查、外部实例与静态字段读写及复合赋值、继承字段查找 | **已完成**；字段泛型实参替换待后续 |
| **S4d-varargs-generics-iface** | 构造器/构造器链松散 varargs 自动打包与 `ACC_VARARGS` 写出；`Signature` 属性解析保留、桥方法按标志跳过；外部接口默认方法分派与外部 `I.super.m()` 检查 | **兼容切片已完成**；不包含 csgc 泛型源码声明、类型推断和类型实参替换 |
| **S4e-ext-iface-impl-overload** | 具体类实现外部接口的抽象方法完整性检查（本地/外部父类实现与默认方法满足）；调用上下文区分 `boolean`/`int` 重载 | **简化检查已完成**；完整多接口冲突与泛型桥接待后续 |
| **S4f-bool-assign-ext-inherit** | 赋值/返回/字段写入等类型兼容路径收紧 `boolean`/`int`；本地子类解析并调用外部父类继承方法，修正外部 `super.m()` 的 `invokespecial` 绑定 | **已完成** |
| **S4g-ext-iface-default-inherit-call** | 本地实现类通过简单名/`this` 调用外部接口默认方法；接口静态方法不进入继承调用解析 | **简化解析已完成**；完整多接口极大特化冲突与方法引用待后续 |
| **S4h-ext-default-conflict-methodref** | 多外部接口默认方法按继承图做极大特化冲突检查，抽象覆写会屏蔽父默认实现；外部类/接口方法引用接入 LambdaMetafactory 链路，并补齐外部接口实现的子类型遍历与显式接收者静态上下文调用 | **已完成**；外部构造器引用、完整泛型桥接与完整 JLS 方法引用适配待后续 |
| **S4i-ctor-ref-generic-cast-iface-edge** | 外部构造器方法引用匹配与 `REF_newInvokeSpecial` 回填；外部方法引用补访问检查，拒绝越权引用接口私有方法和绑定引用静态方法；泛型方法最小实参返回推断，并在擦除调用后生成 `checkcast` 以通过真实 JVM 校验 | **兼容切片已完成**；类级泛型实参、嵌套签名/字段替换、泛型 varargs 与完整方法引用适配待后续 |
| **S4j-generic-hierarchy-member** | 解析外部类 `Signature` 的父类实际参数，沿继承图建立类型变量映射，并将类实参应用到继承字段和方法形参/返回类型；写入与调用实参走细化类型检查；字段读取、方法返回保留擦除成员描述符并补 `checkcast`，打印上下文使用细化引用类型 | **直接父类、直接类型实参切片已完成**；嵌套泛型、数组/通配符替换、泛型构造器/varargs、桥接与完整 JLS 推断待后续 |
| **S4k-generic-multilevel-iface** | 类型变量可沿多级泛型父类透传替换；类直接实现泛型接口、子接口固定父接口实参、实现类继承子接口时，接口默认方法的形参/返回类型均可细化并接入实参检查 | **多级类继承与接口继承直接类型实参已完成**；嵌套参数化类型、通配符/数组、接口字段泛型与完整桥接选择待后续 |
| **S4l-nested-generic-signature** | `AstTypeRef` 保留替换后的 JVM 类型签名；递归处理 `Outer<...>` 实参，并以参数化接收者签名作为下一级字段/方法所属泛型类的初始映射，支持 `box.make("x").getLeft()` 与 `box.pair.left` 这类嵌套链路；sema 驻留字符串移交 AST 生命周期，修正 lower 读取已释放类名的隐患 | **嵌套类类型实参切片已完成**；完整通配符边界、数组元素变量、泛型构造器/varargs 与桥接选择待后续 |
| **S4m-wildcard-invariance-field-write** | 同一泛型 raw 类型的具体嵌套实参按不变性比较，`? extends` / `? super` 按最小包含规则校验；泛型字段写入保留擦除描述符与细化赋值检查，禁止向 extends/无界通配符捕获字段写非 `null`，并补齐 `a.b.c = v` 嵌套字段赋值语法 | **调用实参/字段写入切片已完成**；完整通配符捕获转换、raw 子类参数化父签名映射、泛型桥接选择与数组元素变量待后续 |
| **S4n-raw-subclass-generic-supertype** | 赋值/实参检查可从无类型实参的 raw 外部子类出发，沿多级类继承和接口实现 Signature 建立目标泛型父类型映射，再执行不变性与通配符包含检查；无法完整映射的 raw 同源视图仍回退到未检查 raw 兼容逻辑 | **具体实参继承链/接口链切片已完成**；raw 未检查警告、完整通配符捕获转换、泛型桥接选择与数组元素变量待后续 |
| **S4o-wildcard-capture-write-parameter** | 外部方法形参替换区分类类型变量与方法自有类型变量；`? extends` / 无界通配符接收者的直接写入形参标记为捕获只读，非 `null` 实参报错，`? super` 按下界正常接受写入 | **直接 setter 形参切片已完成**；嵌套泛型形参、函数式消费者、通配符捕获返回值联动与完整 JLS 捕获转换待后续 |
| **S4p-nested-capture-invariant-parameter** | 递归扫描方法形参中的类捕获变量：`Pair<T,T>`、`Consumer<T>` 等不变嵌套类型实参按捕获身份拒绝已构造对象，`? super` 接收者的嵌套不变位置同样收紧；方法签名自身的 `? extends` / `? super` 使用点通配符仍交给类型实参包含规则 | **嵌套不变容器/消费者切片已完成**；多态 lambda 与方法引用的捕获形参推断、捕获返回值联动、完整 JLS 捕获转换待后续 |
| **S4q-poly-capture-target-typing** | 外部泛型函数式接口可解析唯一 SAM 与擦除描述符；lambda/方法引用传入捕获消费者形参时展开目标类型，`? extends` 捕获按上界推断，`? super`/无界捕获按 `Object` 上界检查，显式 lambda 形参与 super 捕获上的窄方法引用报错；修正方法引用实现形参的逆变匹配方向 | **多态捕获目标切片已完成**；窄方法引用桥接生成、完整函数式接口继承/返回泛型推断与完整 JLS 捕获转换待后续 |
| **S4r-poly-lambda-bridge** | lambda/方法引用 AST、IR 与代码生成链路增加特化实例描述符；`invokedynamic` 引导参数按 JDK 形态分别写出擦除 SAM MethodType 与 `instantiatedMethodType`，lambda 合成方法保留 `String` 等捕获上界签名；csgv 合成 SAM 代理按实现句柄形参/接收者插入 `checkcast` | **Metafactory 适配切片已完成**；类层次显式 bridge 方法、`altMetafactory` 与完整方法引用类型适配待后续 |
| **S4s-generic-function-return** | 新增双参数 `AGenericFunction<T,R>` / `AGenericMapperBox<T,R>` 夹具，覆盖 lambda 块/表达式返回、静态方法引用返回、`R=Object` 协变返回、super 捕获输入搭配固定 `R`，以及外层方法擦除为 `Object` 后的调用点 `checkcast`；补齐 lambda 返回类型与方法引用返回不匹配负例 | **类级 R 替换切片已完成**；返回通配符捕获与装箱适配待后续 |
| **S4t-generic-method-return-inference** | `AGenericBox` 新增 `<X> X mapPoly(AGenericFunction<T,X>)`；lambda 首轮按上界 `Object` 检查并收集 return 实际引用类型，方法引用从实现返回类型反推 `X`，二次解析外层泛型签名并同步 lambda/方法引用的 `instantiatedMethodType`；覆盖调用点 `checkcast` 与推断结果无法赋给目标变量的负例 | **方法自有返回变量反向推断切片已完成**；完整约束图、多分支 lub 与嵌套通配符返回推断待后续 |
| **S4u-return-boxing-inference** | 赋值/返回/调用上下文允许原始值装箱到 `Object` 或精确包装类型，AST 合成对应 `Wrapper.valueOf`；方法级 `X` 可从 `int`/`boolean` lambda 或方法引用返回推断为包装类型，csgv lambda 代理为原始返回方法引用补 `valueOf`；新增八个最小 Bootstrap 包装类、装箱目标不兼容负例，并让名字解析跳过基本类型关键字，避免大小写不敏感文件系统把 `byte` 误解析为 `Byte` | **精确装箱推断切片已完成**；拆箱、数值宽化后装箱与完整包装类型子类型待后续 |
| **S4v-unbox-widen-boxing** | 精确包装类型可在赋值、返回、实参、字段/数组写入、复合赋值、算术/一元运算和混合比较中拆箱；数值宽化与装箱可组合（如 `int -> long -> Long`、`int -> Number/Object`），包装类补齐 `Number`/`Serializable` 层次与引用宽化；普通方法返回语句补转换 AST，csgv 方法引用代理补包装返回值拆箱；新增正例、`Integer -> boolean` 与 `Number -> Integer` 负例及方法引用运行时适配用例 | **常用拆箱/宽化装箱/包装子类型切片已完成**；三元混合分支、显式包装 cast、包装缓存、完整 `Number` API 与重载分阶段解析待后续 |
| **S4w-ternary-boxing** | 三元表达式一侧原始、一侧精确包装时先拆包装侧并复用数值/布尔提升；引用公共父类型结果中的原始分支补 `Wrapper.valueOf`，避免分支栈类型不一致；`Number` 增加可覆盖的 `intValue()` 入口，新增数值/布尔/宽化/返回/实参混合正例及 `Integer -> boolean`、`Number -> int` 负例 | **常用三元装箱/拆箱切片已完成**；两侧均为包装类型的完整数值条件合并、三元 poly 目标推断、显式包装 cast 与完整引用 lub 待后续 |
| **S4x-explicit-box-cast** | 显式 cast 识别隐式 `java.lang` 包装名与 `boolean` 原始目标；精确包装可拆箱为同类型或宽化原始类型，原始值可精确装箱或装箱后向 `Number`/`Serializable`/`Object` 引用宽化；窄化拆箱和装箱前数值转换必须嵌套显式原始 cast；新增正例与父类型拆箱、布尔混用、窄化拆箱、宽化装箱负例 | **常用显式包装 cast 切片已完成**；完整 JLS casting conversion 与全部装箱组合上下文待后续 |
| **S4y-wrapper-ternary-lub-cast** | 不同数值包装三元分支双侧拆箱并复用数值提升，结果可在外层赋值/返回上下文重新装箱；`Boolean` 与数值包装等跨体系引用分支取 `Serializable` 公共接口并补 `checkcast` 汇合帧，`Boolean` 条件自动拆箱；无父子/实现关系的 final 包装类型显式 cast 在编译期拒绝；新增 `Byte/Character` 提升、返回装箱、lub 向下还原及负例 | **常用双包装三元合并与兄弟 cast 检查已完成**；完整 JLS 交叉类型 lub、poly 条件推断和全部引用 cast 规则待后续 |
| **S4z-poly-ternary-reference-lub** | 局部变量、赋值、返回和静态字段初始化目标可直接下传引用三元表达式；仅当两个分支均兼容目标且自然 lub 不是目标子类型时补目标 `checkcast`，否则回退既有数值提升/汇合路径。引用 lub 从固定 `Serializable` 扩展为公共类父链与本地/外部接口闭包，优先选择非 `Object` 公共父类，否则选择一个公共接口作为擦除代表；新增多接口目标选择、字段/返回传播、公共父类运行期用例和不兼容负例 | **常用赋值/返回/字段 poly 三元与单边界引用 lub 已完成**；方法实参重载级 poly、嵌套三元完整下传、多边界 intersection 类型保存、泛型接口实参替换和数组 lub 待后续 |
| **S5a-invocation-poly-ternary** | 普通方法与 varargs 实参中的顶层三元先解析条件和两侧分支，但暂缓整体 lub 合并；本地/外部方法重载匹配按候选形参逐个检查分支，选定方法后再通过调用目标上下文完成拆箱、装箱、引用 `checkcast` 和 varargs 打包。构造器与 `this/super` 参数收集复用同一入口；新增多接口实现类按目标接口选择重载、数值分支和多 varargs 三元用例 | **常用方法调用上下文 poly 三元已完成**；完整 JLS 分阶段重载（strict/loose/varargs）、方法/类型变量约束推断、泛型方法实参约束图待后续 |
| **S5b-ctor-branch-stackmap** | StackMap 抽象解释器把 `NEW` 压入的引用建模为 JVM `uninitialized@newPC` 验证类型，并在分支帧中写出 `ITEM_Uninitialized`；`invokespecial <init>` 弹出构造器接收者后，将同一 `NEW` 的其余栈/局部别名统一标记为已初始化类。修复 `new C(cond ? a : b)` 以及分支参数前后仍有其他实参时的帧深度和类型不一致，新增自包含 smoke 用例并由 `java -Xverify:all` 门禁覆盖 | **构造器实参顶层分支的常用 StackMap 路径已完成**；完整 `uninitializedThis` 帧建模、异常边与构造器内赋值别名的全部 JVMS 约束仍待后续 |
| **S5c-nested-ternary-target-frames** | 调用/构造器参数中的嵌套条件递归延迟类型收集，重载候选按叶子分支递归匹配，选定形参后通过 `type_of_expected` 把引用目标继续传入内层三元。引用三元结果对尚未显式同型转型的非空分支统一补 `checkcast`，覆盖局部槽流敏感具体类型（如声明 `Number`、实际帧为 `Integer`）与方法返回超类型在 StackMap 合并时不一致的问题；扩展嵌套/多实参重载正例、嵌套负例、装箱流敏感合并用例和构造器 smoke（嵌套三元、静态工厂调用、显式 cast、装箱/原始混合） | **常用嵌套调用三元与构造器复合参数分支已完成**；完整 JLS 嵌套 poly 数值/装箱约束、泛型方法约束图和完整构造器未初始化别名规则待后续 |
| **S5d-stackmap-reference-lub** | StackMap 合并器不再把两个不同 `OBJECT` 验证类型直接降为 `TOP`；类文件写出层通过同源 IR 类型表和 classpath `ClassLoader` 解析父类/直接接口，普通类沿父链找首个公共类，仅共享 `Object` 时继续选择共同接口，外部 JDK 类（如 `Integer/Long -> Number`）与同文件实现类均可生成准确汇合帧。新增 `ControlFlowMerge` smoke 并由 `java -Xverify:all` 与 csgv 双轨覆盖 | **常用类父链/单公共接口汇合已完成**；完整交叉类型与 `uninitializedThis` 全量约束仍待后续 |
| **S5e-max-iface-array-exception** | 多接口公共类型按极大特化选择：过滤被更具体公共接口严格继承的候选，唯一极大接口进入验证帧（`P2 extends P1` 选 `P2`），多个不可比较极大接口退回 `Object`；sema 与 StackMap 同步支持数组类型 lub：数组按引用类型参与 `Object/Cloneable/Serializable` 子类型判断，`S[]/T[]` 按组件递归构造 covariant 数组类型（接口与公共父类元素精确合并），原始数组不同或维度无法对齐时回退 `Object`；异常边合并时把 handler 帧中未初始化局部槽失效为 `TOP`，并让 try/catch/finally 多路径局部接口/数组槽按新规则汇合。新增 `StackMapMerge` smoke 双轨覆盖 | **常用多接口极大特化、数组组件 lub 与异常边引用槽合并已完成**；完整多接口交叉类型（多边界表示）、数组与 `Cloneable/Serializable` 接口目标细化和 `uninitializedThis` 全量规则仍待后续 |
| **S5f-array-ifaces-uninit-this** | 数组类型在 sema 赋值模型中直接实现 `java/io/Serializable` 与 `java/lang/Cloneable`，覆盖局部/字段/数组写入、返回、方法/构造器实参与 poly 三元目标类型推断；不同数组分支按目标接口补 `checkcast`，字段与数组写入也通过 `type_of_expected` 下传目标类型；新增内置 `rt/java/lang/Cloneable.java`，csgv 数组 `instanceof/checkcast` 同步识别两接口。StackMap 构造器入口将 `local0` 建模为 `uninitializedThis`，经 `aload/astore/dup/分支合并` 跟踪别名；`invokespecial <init>` 校验 `new` 对象类或本类/直接父类目标，初始化后统一替换局部与栈中的别名；未初始化接收者禁止普通调用与对象操作，异常边未初始化槽继续失效为 `TOP`。新增 `CtorUninit`、`ArrayInterfaces` smoke 双轨覆盖 | **数组接口赋值与构造器 uninitializedThis 常用全链路已完成**；完整多接口交叉类型表示与混合初始化路径上更细的 `flagThisUninit` 验证规则仍待后续 |
| **Syntax-flow** | `do-while`、`continue`、带标签 `break`/`continue` 与标签块、`if/while/for/else` 单语句体；lower 保留 `ST_FOR` 独立 init/cond/update 块保证 `continue` 跳更新表达式；codegen 统一 `CgFrame` 解析多标签 break/continue patche，并扩展不可达/终止分析 | **循环与标签控制流完整常用路径已完成** | smoke `SyntaxFlow`；`for_scope`、`foreach_array`、`loop_backedge`、`loop_true_return`、`switch_break_out` |
| **MultiCatch-TWR-Throws** | multi-catch 多异常表项共享 handler、备选公共上界与互为子类编译期拒绝；try-with-resources 支持声明资源、Java 9 资源变量复用、资源预置 null/逆序关闭/先于用户 catch·finally 关闭、`return`/`break`/`continue` 穿过内联关闭、finally 异常边帧；`throws` 解析与 classfile `Exceptions` 属性读写、受检异常传播检查（方法 throws、catch、外部 classfile 与 TWR 隐式 close），新增 `AutoCloseable`/`IOException`/`Error` 引导类 | **核心语法与常用受检异常检查已完成**；关闭异常抑制（`addSuppressed`）、资源变量 effectively final 精确诊断待后续 | smoke `MultiCatch`、`TryWithResources`、`TryWithResourcesFinally`、`TryWithResourcesVarRef`、`ThrowsChecked`；`multi_catch_related`、`throws_unreported`、`throws_not_throwable`、`twr_not_autocloseable`、`twr_unreported_close`、`twr_resource_reassign` |
| **CSIT** | x86_64 基线即时编译器：热方法计数、`csit_x64` 机器码生成、`csit_runtime` 运行期辅助与原生嵌套调用、调用点直呼与内联退帧、极小静态方法零帧内联、deopt 回退解释器、可执行内存管理、统计与开关 | **已完成（基线 + 调用点优化）**；寄存器分配、一般方法内联、OSR 与 Linux/macOS 后端待后续 | `tests/csit.ps1`（`ArithOps`/`HotLoops`/`LambdaExceptions`/`InlineT` 差分 + `Bench` 基准） |
| **M5** | 选修：generics 擦除 / record / GC 或验证器 | 待定 |

**硬原则**

- 可降级为已有字节码的糖，优先只改 csgc。
- 新 opcode 或新对象模型：`csgc` + `csgv` + `csgp` + `opcodes.md` + 用例一起做。
- 「能跑 javac」与「多语法」冲突时，先保执行语义，再加糖。

### 非目标

- 兼容全部 Java SE / 全部 JVMS 指令
- 真实 OpenJDK 类库与模块路径
- 完整 JMM、`volatile` 可见性证明、`j.u.c`
- 性能对标 HotSpot
- 安全沙箱与完整 verify
