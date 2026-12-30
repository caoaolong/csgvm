#include "vm_internal.h"
#include <stdlib.h>
#include <string.h>

static void vm_object_bind(Vm *vm)
{
    vm->arena_alloc = vm_arena_alloc;
    vm->arena_calloc = vm_arena_calloc;
    vm->arena_dup_str = vm_arena_dup_str;
    vm->heap_alloc = heap_alloc;
    vm->heap_new_string = heap_new_string;
    vm->heap_release = heap_release;
    vm->alloc_exception = vm_alloc_exception;
    vm->throw_exception = throw_exception_at;
    vm->throw_null_pointer = throw_null_pointer;
    vm->intern_class_obj = intern_class_obj;
    vm->class_link = class_link;
    vm->ensure_prepared = ensure_prepared;
    vm->ensure_initialized = ensure_initialized;
    vm->system_classloader_handle = vm_system_classloader_handle;
    vm->find_main_class_obj = vm_find_main_class_obj;
    vm->execute = execute;
}

void vm_object_init(Vm *vm)
{
    if (!vm)
        return;
    memset(vm, 0, sizeof(*vm));
    vm->system_classloader_h = -1;
    vm_object_bind(vm);
}

Vm *vm_object_create(void)
{
    Vm *vm = (Vm *)calloc(1, sizeof(*vm));
    if (!vm)
        return NULL;
    vm_object_init(vm);
    return vm;
}

void vm_object_destroy(Vm *vm)
{
    if (!vm)
        return;
    if (vm->heap_release)
        vm->heap_release(vm);
    free(vm);
}
