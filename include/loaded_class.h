#ifndef LOADED_CLASS_H
#define LOADED_CLASS_H

#include "classfile.h"
#include <stddef.h>
#include <stdint.h>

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

/* 已加载类的运行时元数据对象。
   通过 loaded_class_create 创建，使用 self->init 初始化类名与热点标记，
   使用 self->free 释放内部字段，使用 self->destroy 释放内部字段并销毁对象。 */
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
    /* 类链接期一次性算好的父类链：super_chain[d] 是距本类 d 代的祖先（[0] 为本类），
       super_depth 为父类链长度（java/lang/Object 为 0）。class_is_subtype 对已链接的
       类目标用一次下标比较代替沿 super 指针逐级遍历。 */
    int32_t super_depth;
    struct LoadedClass **super_chain;

    /* OOP 方法 */
    int (*init)(struct LoadedClass *self, const char *name);
    void (*free)(struct LoadedClass *self);
    void (*destroy)(struct LoadedClass *self);
} LoadedClass;

LoadedClass *loaded_class_create(void);
void loaded_class_destroy(LoadedClass *lc);

#endif