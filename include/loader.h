#ifndef LOADER_H
#define LOADER_H

#include "classfile.h"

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
    ClValue *inst_slot_proto;
    /* 该类对应 java/lang/Class 对象的堆句柄 + 1（0 表示未缓存），供 getClass 快路径复用 */
    int class_obj_h1;
    /* hashCode()I 的实现归属：0=未判定 1=继承自 Object（身份哈希） 2=被覆写 */
    int hash_impl;
    /* java/lang/String 标记：字符串热路径用一次字节比较代替反复 strcmp 类名 */
    uint8_t is_string_class;
} LoadedClass;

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

#endif
