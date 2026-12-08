#ifndef VM_H
#define VM_H

/* classpath 可为 NULL（默认用入口 .class 所在目录）；entry 为 Main.class 路径或类名 */
int vm_run_class(const char *classpath, const char *entry, int trace);

#endif
