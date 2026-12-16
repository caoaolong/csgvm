#ifndef VM_H
#define VM_H

typedef struct csg_vm csg_vm_t;

/* VM */
struct csg_vm
{
   char *classpath;
   int trace;
   int last_status;

   int (*run_class)(csg_vm_t *self, const char *classpath, const char *entry);
   int (*run)(csg_vm_t *self, const char *entry);
   int (*set_classpath)(csg_vm_t *self, const char *classpath);
   void (*set_trace)(csg_vm_t *self, int trace);
   void (*destroy)(csg_vm_t *self);
};

csg_vm_t *csg_vm_create(const char *classpath, int trace);
void csg_vm_destroy(csg_vm_t *vm);

int vm_run_class(const char *classpath, const char *entry, int trace);

#endif
