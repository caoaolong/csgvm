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

enum {
    CL_INIT_NONE = 0,
    CL_INIT_BUSY = 1,
    CL_INIT_DONE = 2
};

/* 每个常量池项一个 invokedynamic 调用点（定义在 vm.c，loader 只负责释放数组） */
struct CsgCallSite;

typedef struct LoadedClass {
    char *name;       /* 二进制名，如 Util */
    ClassFile cf;
    uint8_t *bytes;   /* 原始文件缓冲，随 LoadedClass 释放 */
    int init_state;   /* CL_INIT_* */
    ClValue *statics; /* 长度 = cf.fields_count；未初始化时为 NULL */
    /* 已链接的 invokedynamic 调用点，长度 = cf.cp_count；懒分配 */
    struct CsgCallSite *call_sites;
    /* 父类缓存：super_linked 置位后 super 才是「已解析」的结论
       （NULL 表示父类是 java/lang/Object 或无法解析） */
    struct LoadedClass *super;
    int super_linked;
    int monitor_count; /* 静态 synchronized 单线程可重入计数 */
} LoadedClass;

typedef struct ClassLoader ClassLoader;

/* classpath 为目录列表；Windows 用 ';'，Unix 用 ':' 或 ';'。NULL/空视为 "." */
ClassLoader *cl_create(const char *classpath);
void cl_free(ClassLoader *cl);

/* 已加载则返回缓存；否则从 classpath 读入。失败返回 NULL（已向 stderr 报错）。
   缓存键为 ClassFile 的 this_class 二进制名。 */
LoadedClass *cl_load(ClassLoader *cl, const char *binary_name);
/* 从给定 .class 路径加载并按 this_class 名缓存（入口类用）。 */
LoadedClass *cl_load_file(ClassLoader *cl, const char *path);
LoadedClass *cl_find(ClassLoader *cl, const char *binary_name);

/* java/lang、java/io 等引导类名：不落盘加载 */
int cl_is_bootstrap_name(const char *binary_name);

/* 在 classpath 上查找 name.class，找到则把绝对/拼接路径写入 path_buf。成功返回 0。 */
int cl_find_class_file(const char *classpath, const char *binary_name,
                       char *path_buf, size_t path_cap);

#endif
