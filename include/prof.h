#ifndef PROF_H
#define PROF_H

#include <stddef.h>

/* 轻量启动剖析：CSG_PROF=1 时启用。
   - 具名计数器（耗时 ms + 次数），slot 由 prof_slot(name) 惰性分配
   - 热点方法采样直方图（prof_sample_method）
   - prof_mark(tag) 打印当前时间点 + 计数器快照；进程退出时自动 prof_dump() */

int prof_enabled(void);
double prof_now_ms(void);

int prof_slot(const char *name);
void prof_add(int slot, double ms, long count);
void prof_mark(const char *tag);
void prof_dump(void);

/* 热点采样：owner/method 可为 NULL */
void prof_sample_method(const char *owner, const char *method);

/* 原生方法统计（与字节码采样分表）：按累计耗时排序，同时记录调用次数 */
void prof_sample_native(const char *owner, const char *method, double ms);

/* 便捷宏：只在启用时取时间 */
#define PROF_T0() (prof_enabled() ? prof_now_ms() : 0.0)
#define PROF_ADD(slot, t0, count)                        \
    do {                                                 \
        if (prof_enabled()) prof_add((slot), prof_now_ms() - (t0), (count)); \
    } while (0)

#endif /* PROF_H */
