#ifndef LOADER_H
#define LOADER_H

#include "classfile.h"
#include <string.h>

/* VM 轻量对象/热点类型判定用的良已知类型编号：
   每个类型名只在加载/调用点首次出现时查表一次，后续同/跨类型检查用整数比较与位掩码。 */
enum {
    WK_NONE = 0,
    WK_JAVA_LANG_OBJECT,
    WK_JAVA_LANG_CLASS,
    WK_JAVA_LANG_STRING,
    WK_JAVA_LANG_COMPARABLE,
    WK_JAVA_LANG_ITERABLE,
    WK_JAVA_LANG_CLONEABLE,
    WK_JAVA_LANG_AUTOCLOSEABLE,
    WK_JAVA_IO_SERIALIZABLE,
    WK_JAVA_IO_CLOSEABLE,
    WK_JAVA_UTIL_MAP,
    WK_JAVA_UTIL_SET,
    WK_JAVA_UTIL_COLLECTION,
    WK_JAVA_UTIL_ITERATOR,
    WK_JAVA_UTIL_ENUMERATION,
    WK_JAVA_UTIL_PROPERTIES,
    WK_JAVA_UTIL_HASHTABLE,
    WK_JAVA_UTIL_DICTIONARY,
    WK_JAVA_UTIL_SERVICELOADER,
    WK_JAVA_LANG_ANNOTATION_ANNOTATION,
    WK_JAVA_LANG_REFLECT_TYPE,
    WK_JAVA_LANG_REFLECT_PARAMETERIZEDTYPE,
    WK_JAVA_LANG_REFLECT_GENERICARRAYTYPE,
    WK_JAVA_LANG_REFLECT_WILDCARDTYPE,
    WK_JAVA_LANG_REFLECT_TYPEVARIABLE,
    WK_JAVA_LANG_REFLECT_ANNOTATEDELEMENT,
    WK_JAVA_LANG_REFLECT_ANNOTATEDTYPE,
    WK_JAVA_LANG_REFLECT_GENERICDECLARATION,
    WK_JAVA_LANG_REFLECT_MEMBER,
    WK_JAVA_LANG_REFLECT_METHOD,
    WK_JAVA_LANG_REFLECT_EXECUTABLE,
    WK_JAVA_LANG_REFLECT_ACCESSIBLEOBJECT,
    WK_JAVA_LANG_REFLECT_CONSTRUCTOR,
    WK_JAVA_LANG_REFLECT_FIELD,
    WK_JAVA_LANG_REFLECT_PARAMETER,
    WK_JAVA_LANG_INVOKE_METHODTYPE,
    WK_JAVA_LANG_INVOKE_METHODHANDLE,
    WK_JAVA_LANG_INVOKE_METHODHANDLES_LOOKUP,
    WK_JAVA_LANG_INVOKE_VARHANDLE,
    WK_JAVA_NIO_FILE_PATH,
    WK_JAVA_NIO_FILE_WATCHABLE,
    WK_JAVA_NIO_FILE_DIRECTORYSTREAM,
    WK_SUN_NIO_FS_WINDOWSPATH,
    WK_COUNT
};
uint16_t csg_well_known_id(const char *name);

/* 原始类型二进制名（int/boolean/...）快速判定：首字符分派，
   避免热点上对普通类名做整串 9 次 strcmp。 */
static inline int csg_prim_class_name(const char *s) {
    if (!s || !s[0]) return 0;
    switch (s[0]) {
        case 'b': return strcmp(s, "byte") == 0 || strcmp(s, "boolean") == 0;
        case 'c': return strcmp(s, "char") == 0;
        case 'd': return strcmp(s, "double") == 0;
        case 'f': return strcmp(s, "float") == 0;
        case 'i': return strcmp(s, "int") == 0;
        case 'l': return strcmp(s, "long") == 0;
        case 's': return strcmp(s, "short") == 0;
        case 'v': return strcmp(s, "void") == 0;
        default: return 0;
    }
}

/* 静态/实例字段槽：类别 2（long/double）占连续两槽，第二槽 kind=TOP */
typedef struct {
    uint8_t kind;     /* 0=int, 1=ref, 2=null, 3=long, 4=top, 5=float, 6=double */
    union {
        int32_t data;
        int64_t ldata;
        float fdata;
        double ddata;
    };
} ClValue;

enum {
    CL_VAL_INT = 0,
    CL_VAL_REF = 1,
    CL_VAL_NULL = 2,
    CL_VAL_LONG = 3,
    CL_VAL_TOP = 4,
    CL_VAL_FLOAT = 5,
    CL_VAL_DOUBLE = 6
};

/* 准备（静态默认值）与初始化（<clinit>）分阶段 */
enum {
    CL_PREP_NONE = 0,
    CL_PREP_DONE = 1
};

enum {
    CL_INIT_NONE = 0,
    CL_INIT_BUSY = 1,
    CL_INIT_DONE = 2
};

/* 每个常量池项一个 invokedynamic 调用点（定义在 vm.c，loader 只负责释放数组） */
struct CsgCallSite;
struct LoadedClass;

/* 类链接期一次性确定的方法表项：vtable 在前、itable 默认实现紧随其后，
   由 LoadedClass.dispatch 单块持有，method_index 提供 name+desc 的哈希索引。 */
typedef struct VmDispatchSlot {
    const char *name;
    const char *desc;
    struct LoadedClass *decl;
    const MethodInfo *m;
    uint32_t hash;
    uint32_t pad;
} VmDispatchSlot;

typedef struct LoadedClass {
    char *name;       /* 二进制名，如 Util 或 java/lang/Object */
    ClassFile cf;
    uint8_t *bytes;   /* 原始文件缓冲，随 LoadedClass 释放 */
    size_t bytes_len; /* 原始文件字节数 */
    int prep_state;   /* CL_PREP_*：静态槽是否已分配默认值 */
    volatile int init_state;   /* CL_INIT_* */
    volatile unsigned long init_owner; /* 正在执行 <clinit> 的线程 ID（0 表示无） */
    ClValue *statics; /* 长度 = 静态槽数；未准备时为 NULL */
    /* 已链接的 invokedynamic 调用点，长度 = cf.cp_count；懒分配 */
    struct CsgCallSite *call_sites;
    /* 父类缓存：super_linked 置位后 super 才是「已解析」的结论
       （NULL 表示父类是 java/lang/Object 或无法解析） */
    struct LoadedClass *super;
    int super_linked;
    int monitor_count; /* 静态 synchronized 单线程可重入计数 */
    /* 常量池解析缓存：按 cp 下标索引，由 vm.c 惰性分配/填充，loader 只负责释放 */
    void *cp_field_res;
    void *cp_method_res;
    void *cp_class_res;
    int cp_res_cap;
    /* 定义该类的 Java ClassLoader 句柄；-1 表示由 VM 默认应用加载器加载。
       通过 ClassLoader.defineClass1 动态定义的类记录调用者 ClassLoader 实例，
       使 clearReferencesJdbc 中的 Class.getClassLoader() 身份比较保持稳定。 */
    int classloader_handle;
    /* 直接接口的已解析类缓存，长度为 cf.interfaces_count；NULL 表示尚未成功解析。 */
    struct LoadedClass **iface_cache;
    /* 反射元数据缓存（Method/Annotation/Method[] 等句柄），由 vm_reflect 惰性分配，loader 释放 */
    void *refl_cache;
    /* 实例字段槽基偏移与默认值模板缓存，消除每次 new 沿继承链重复解析 */
    int inst_base_ready;
    int inst_base;
    int inst_slot_ready;
    int inst_slot_count;
    uint64_t *inst_slot_proto;   /* 无标签 8 字节实例槽默认值模板 */
    uint8_t *inst_slot_kinds;    /* 按绝对槽位：ValueKind（类型由类元数据决定） */
    /* 该类对应 java/lang/Class 对象的堆句柄 + 1（0 表示未缓存），供 getClass 快路径复用 */
    int class_obj_h1;
    /* hashCode()I 的实现归属：0=未判定 1=继承自 Object（身份哈希） 2=被覆写 */
    int hash_impl;
    /* equals(Object)Z 的实现归属：0=未判定 1=继承自 Object（身份相等） 2=被覆写 */
    int equals_impl;
    /* java/lang/String 标记：字符串热路径用一次字节比较代替反复 strcmp 类名 */
    uint8_t is_string_class;
    /* java/net/Inet* 标记：内联缓存热路径不再每次 strncmp 类名 */
    uint8_t is_inet_class;
    /* java/lang/Object 标记：类型检查热路径不再对每个非 Object 父类做 strcmp */
    uint8_t is_object_class;
    uint8_t pad_after_flags;
    /* 良已知类型编号（WK_*），类型检查热点用整数/位掩码代替 strcmp 类名 */
    uint16_t wk;
    /* 类链接期一次性计算的结果（link_state: 0=未链接 1=链接中 2=完成 3=失败回退旧路径） */
    uint8_t link_state;
    uint8_t link_pad[3];
    int32_t inst_total_slots;     /* 本类及父类全部实例槽位数 */
    int32_t *inst_field_slot;     /* 按 fields 下标：实例字段绝对槽位；static 字段为 -1 */
    int32_t *static_field_slot;   /* 按 fields 下标：静态字段槽位；实例字段为 -1 */
    VmDispatchSlot *dispatch;     /* [0, vtable_count) 为 vtable，之后为 itable 默认实现 */
    int32_t *method_index;        /* 开放寻址哈希表，存 dispatch 下标 + 1；0 表示空 */
    int32_t vtable_count;
    int32_t itable_count;
    int32_t dispatch_count;
    int32_t method_index_cap;
} LoadedClass;

/* 短字符串逐字节内联比较：避免热点上为短类名/方法名走 PLT 进 DLL 的 strcmp。 */
static inline int csg_streq(const char *a, const char *b) {
    while (*a == *b) {
        if (!*a) return 1;
        a++;
        b++;
    }
    return 0;
}

/* ===== 常量池级解析缓存结构（由 vm 惰性分配/填充，loader 负责释放） ===== */
typedef struct {
    uint8_t state;      /* 0=未解析 1=已解析 */
    uint8_t is_static;
    uint8_t kind;       /* 描述符首字符 */
    uint8_t pad0;
    int32_t slot;       /* 实例：已含父类基址的绝对槽位；静态：static_slot_index */
    LoadedClass *decl;
} CpFieldRes;

/* 多态扩展项：热调用点单态缓存走 ic_*，只有多态调用点才按需分配该扩展块 */
#define CP_PIC_EXTRA 7
typedef struct {
    LoadedClass *recv[CP_PIC_EXTRA];
    LoadedClass *decl[CP_PIC_EXTRA];
    const MethodInfo *m[CP_PIC_EXTRA];
    void *entry[CP_PIC_EXTRA];  /* 对应目标的 CSIT 入口指针，未编译时为 NULL */
    uint8_t next;
} CpMethodPic;

typedef struct CpMethodRes {
    /* 热字段集中在前 64 字节：每次 invoke* 快速路径都会读取 state/kind/argc/fast_tag 和内联缓存。
       原来的 7 项多态 PIC 内嵌使结构体约 256B，按常量池下标数组分配后缓存密度很低；
       现将多态扩展移至懒分配的 CpMethodPic，热结构体仅约 96B。 */
    uint8_t state;      /* 0=未解析 1=可走快速路径 2=每次都走原慢路径（含特判/失败） */
    uint8_t kind;       /* 0=invokevirtual 1=invokespecial 2=invokestatic 3=invokeinterface */
    uint8_t is_static;  /* 目标方法是否为 static */
    uint8_t pad0;
    uint8_t fast_tag; /* 0=无, 1=String virt, 2=String* static, 3=Unsafe, 4=Base64, 5=VarHandle, 6=FieldUpdater, 7=VM 内建虚方法, 8=VM 内建静态方法（7/8 的子操作见 pad0） */
    uint8_t pad1;
    uint16_t sv_tag; /* 低 8 位=String 虚方法子操作，高 8 位=owner 分类；0=未分类走兼容 strcmp */
    int32_t argc;
    /* 慢路径特殊分支缓存（vm_invoke_virtual_slow 内的分派标签，0=未分类） */
    int32_t slow_tag;
    /* 单态内联缓存（invokevirtual / invokeinterface）：接收者实际类 → 选中实现 */
    LoadedClass *ic_recv;
    LoadedClass *ic_decl;
    const MethodInfo *ic_m;
    void *ic_entry;     /* 与 ic_m 配套的 CSIT 机器码入口；未编译时为 NULL */
    LoadedClass *lc;    /* 常量池点名的类（cl_load(owner)） */
    LoadedClass *decl;  /* 静态/特殊绑定的目标声明类 */
    const MethodInfo *m;
    const char *name;
    const char *desc;
    const char *owner;
    CpMethodPic *pic;   /* 懒分配的多态扩展项；单态命中不触碰 */
    /* state=2 慢路径通用链接快跳守卫：同一非 fake 接收者类下，整条 owner/name 特判链
       未命中任何分支后，后续调用直接跳 generic_resolve。与 pad1 早分派类别互不冲突，
       且不再受 fast_tag == 0 限制。 */
    LoadedClass *ic_generic_recv;
    uint8_t ic_generic_ready;
    uint8_t ic_generic_pad[7];
} CpMethodRes;

typedef struct {
    LoadedClass *lc;       /* 类符号解析结果（数组/失败不缓存） */
    int32_t ldc_handle;    /* ldc String/Class/MethodType 的常驻堆对象 */
    uint8_t ldc_ready;
    uint8_t pad0[3];
    /* checkcast/instanceof 单态结果 IC：目标类固定为 lc，只缓存一个实际类。 */
    LoadedClass *sub_recv;
    uint8_t sub_ready;
    uint8_t sub_result;
    uint8_t sub_pad[6];
    /* checkcast/instanceof 多态扩展槽：同一调用点常见 2~4 种实际类，避免交替 Miss。 */
    LoadedClass *sub_recv_alt[3];
    uint8_t sub_ready_alt[3];
    uint8_t sub_result_alt[3];
    uint8_t sub_next;
    /* 调用点首次解析后缓存：良已知类型编号 + cl_load 失败标记（避免伪类型每次重试 cl_load） */
    uint16_t wk;
    uint8_t wk_ready;
    uint8_t lc_miss;
} CpClassRes;

typedef struct ClassLoader ClassLoader;

/* classpath 为 App 目录列表；Windows 用 ';'，Unix 用 ':' 或 ';'。NULL/空视为 "."。
   内部自动创建 Bootstrap（parent）；bootstrap_path 为 NULL 时用环境变量
   CSG_BOOTSTRAP，再回退 build/rt/bootstrap。 */
ClassLoader *cl_create(const char *classpath);
ClassLoader *cl_create_with_bootstrap(const char *classpath, const char *bootstrap_path);
void cl_free(ClassLoader *cl);

/* J3：平台类库自动发现结果（mode: jdk17 / override / rt / unknown）。 */
int cl_bootstrap_ensure(void);
const char *cl_bootstrap_path(void);
const char *cl_bootstrap_source(void);
const char *cl_bootstrap_mode(void);
int cl_bootstrap_is_jdk17(void);
void cl_bootstrap_print_summary(void);

/* 已加载则返回缓存；否则按双亲委派加载。失败返回 NULL（已向 stderr 报错）。
   java/ 引导名只由 Bootstrap 定义；App 从不从 -cp 加载。 */
LoadedClass *cl_load(ClassLoader *cl, const char *binary_name);
/* 从给定 .class 路径加载并按 this_class 名缓存（入口类用，记入调用方 loader）。 */
LoadedClass *cl_load_file(ClassLoader *cl, const char *path);
LoadedClass *cl_find(ClassLoader *cl, const char *binary_name);
/* 沿 parent 链查找已缓存类 */
LoadedClass *cl_find_any(ClassLoader *cl, const char *binary_name);

/* java/lang、java/io 等引导类名：须由 Bootstrap 定义，App 不得从磁盘加载 */
int cl_is_bootstrap_name(const char *binary_name);
/* 没有源文件的内建引导类：目前仅 java/lang/Object（由 VM 合成字节码） */
int cl_is_bootstrap_whitelist(const char *binary_name);

/* 在 classpath 上查找 name.class，找到则把绝对/拼接路径写入 path_buf。成功返回 0。 */
int cl_find_class_file(const char *classpath, const char *binary_name,
                       char *path_buf, size_t path_cap);

/* 在 classpath 上查找包目录（binary_name 形如 java/io）；目录存在返回 0。 */
int cl_find_package_dir(const char *classpath, const char *binary_name,
                        char *path_buf, size_t path_cap);

/* 运行时合成类（lambda 代理）：ClassFile 所有权转移给 LoadedClass。 */
LoadedClass *cl_define_synthetic(ClassLoader *cl, ClassFile *cf, const char *name);

/* 可执行 jar 的 META-INF/MANIFEST.MF 主段属性。字段为 malloc 字符串或 NULL，
   使用完毕后调用 cl_manifest_free。成功返回 0，读取/解析失败返回 -1。 */
typedef struct ClManifest {
    char *main_class;
    char *start_class;
    char *spring_boot_classes;
    char *spring_boot_lib;
    char *spring_boot_version;
} ClManifest;

int cl_manifest_read(const char *jar_path, ClManifest *out);
void cl_manifest_free(ClManifest *m);

/* 释放 cp_method_res 数组及其中懒分配的多态 PIC 扩展块 */
void cp_method_res_dispose(void *raw, int cap);

#endif
