#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "opcode.h"
#include "vm.h"

/* 解析常量池中的 Class 条目，返回类名（失败返回 NULL） */
static const char *csgv_vm_resolve_class(csgv_vm_t *self, uint16_t index)
{
    if (!self || !self->classfile || index == 0 ||
        index >= self->classfile->binary->constant_pool_count)
    {
        return NULL;
    }
    return self->classfile->class_name(self->classfile, index);
}

/* 按类名查找或创建类对象，返回引用句柄（失败返回 0） */
static uint32_t csgv_vm_resolve_class_object(csgv_vm_t *self,
                                             const char *name)
{
    csgv_class_object_t *resized;
    char *copy;

    if (!self || !name || name[0] == '\0')
    {
        return 0;
    }

    /* 同名类复用同一类对象 */
    for (uint32_t i = 0; i < self->class_count; i++)
    {
        if (strcmp(self->classes[i].name, name) == 0)
        {
            return i + 1;
        }
    }

    if (self->class_count == self->class_capacity)
    {
        uint32_t capacity = self->class_capacity ? self->class_capacity * 2 : 8;

        resized = (csgv_class_object_t *)realloc(
            self->classes, capacity * sizeof(*self->classes));
        if (!resized)
        {
            return 0;
        }
        self->classes = resized;
        self->class_capacity = capacity;
    }

    copy = strdup(name);
    if (!copy)
    {
        return 0;
    }
    self->classes[self->class_count].name = copy;
    self->class_count++;
    return self->class_count;
}

/* 解析常量池中的 Methodref / InterfaceMethodref（成功返回 0） */
static int csgv_vm_resolve_method(csgv_vm_t *self, uint16_t index,
                                  csgv_method_ref_t *out)
{
    const csgv_cp_info_t *cp;
    const csgv_cp_info_t *name_and_type;
    const char *owner;
    const char *name;
    const char *descriptor;

    if (!self || !self->classfile || !out || index == 0 ||
        index >= self->classfile->binary->constant_pool_count)
    {
        return -1;
    }
    /* 获取函数的 Methodref */
    cp = &self->classfile->binary->constant_pool[index];
    if (cp->tag != CSGV_CP_METHODREF &&
        cp->tag != CSGV_CP_INTERFACE_METHODREF)
    {
        return -1;
    }

    if (cp->data.ref.name_and_type_index == 0 ||
        cp->data.ref.name_and_type_index >=
            self->classfile->binary->constant_pool_count)
    {
        return -1;
    }
    /* 获取函数的 NameAndType */
    name_and_type = &self->classfile->binary
                         ->constant_pool[cp->data.ref.name_and_type_index];
    if (name_and_type->tag != CSGV_CP_NAME_AND_TYPE)
    {
        return -1;
    }
    /* 获取该函数的所有者（类名） */
    owner = self->classfile->class_name(self->classfile,
                                        cp->data.ref.class_index);
    /* 获取函数名称 */
    name = self->classfile->utf8(
        self->classfile, name_and_type->data.name_and_type.name_index);
    /* 获取函数描述符（入参列表和返回值） */
    descriptor = self->classfile->utf8(
        self->classfile,
        name_and_type->data.name_and_type.descriptor_index);
    if (!owner || !name || !descriptor)
    {
        return -1;
    }

    out->owner = owner;
    out->name = name;
    out->descriptor = descriptor;
    return 0;
}

/* 按类名加载并解析目标类（失败返回 NULL） */
static csgv_classfile_t *csgv_vm_load_class(csgv_vm_t *self,
                                            const char *name)
{
    csgv_classfile_t *classfile;
    csgv_loaded_class_t *resized;
    char *copy;

    if (!self || !self->jar || !name || name[0] == '\0')
    {
        return NULL;
    }

    /* 已加载过的类直接复用 */
    for (uint32_t i = 0; i < self->loaded_count; i++)
    {
        if (strcmp(self->loaded_classes[i].name, name) == 0)
        {
            return self->loaded_classes[i].classfile;
        }
    }

    classfile = self->jar->create_classfile(self->jar, name);
    if (!classfile)
    {
        return NULL;
    }
    if (!classfile->parse(classfile))
    {
        free(classfile->full_name);
        mz_free(classfile->bytecode);
        free(classfile);
        return NULL;
    }

    copy = strdup(name);
    if (!copy)
    {
        csgv_classfile_binary_destroy(classfile->binary);
        free(classfile->full_name);
        mz_free(classfile->bytecode);
        free(classfile);
        return NULL;
    }

    if (self->loaded_count == self->loaded_capacity)
    {
        uint32_t capacity = self->loaded_capacity ? self->loaded_capacity * 2
                                                  : 8;

        resized = (csgv_loaded_class_t *)realloc(
            self->loaded_classes, capacity * sizeof(*self->loaded_classes));
        if (!resized)
        {
            free(copy);
            csgv_classfile_binary_destroy(classfile->binary);
            free(classfile->full_name);
            mz_free(classfile->bytecode);
            free(classfile);
            return NULL;
        }
        self->loaded_classes = resized;
        self->loaded_capacity = capacity;
    }

    self->loaded_classes[self->loaded_count].name = copy;
    self->loaded_classes[self->loaded_count].classfile = classfile;
    self->loaded_classes[self->loaded_count].binary = classfile->binary;
    self->loaded_count++;
    return classfile;
}

/* 在指定类中按方法名和描述符查找方法（失败返回 NULL） */
static const csgv_method_info_t *csgv_vm_find_method(
    csgv_vm_t *self, csgv_classfile_t *classfile, const char *name,
    const char *descriptor)
{
    csgv_classfile_binary_t *binary;

    if (!self || !classfile || !classfile->binary || !name || !descriptor ||
        !classfile->binary->methods)
    {
        return NULL;
    }
    binary = classfile->binary;
    for (uint16_t i = 0; i < binary->methods_count; i++)
    {
        csgv_method_info_t *method = &binary->methods[i];
        const char *method_name = classfile->utf8(classfile, method->name_index);
        const char *method_descriptor = classfile->utf8(
            classfile, method->descriptor_index);

        if (method_name && method_descriptor &&
            strcmp(method_name, name) == 0 &&
            strcmp(method_descriptor, descriptor) == 0)
        {
            return method;
        }
    }
    return NULL;
}

/* 计算方法描述符的参数所占的槽数（失败返回 -1） */
static int vm_method_arg_slots(const char *descriptor)
{
    const char *p = descriptor;
    int slots = 0;

    if (!p || *p != '(')
    {
        return -1;
    }
    p++;
    while (*p && *p != ')')
    {
        if (*p == '[')
        {
            while (*p == '[')
            {
                p++;
            }
            if (*p == 'L')
            {
                p = strchr(p, ';');
                if (!p)
                {
                    return -1;
                }
            }
            else if (!strchr("ZBCSIJFD", *p))
            {
                return -1;
            }
            p++;
            slots += 1;
        }
        else if (*p == 'L')
        {
            p = strchr(p, ';');
            if (!p)
            {
                return -1;
            }
            p++;
            slots += 1;
        }
        else if (*p == 'J' || *p == 'D')
        {
            p++;
            slots += 2;
        }
        else if (strchr("ZBCSIF", *p))
        {
            p++;
            slots += 1;
        }
        else
        {
            return -1;
        }
    }
    if (*p != ')')
    {
        return -1;
    }
    return slots;
}

/* 执行 ldc：从常量池取常量并压栈 */
static int vm_opcode_ldc(csgv_vm_t *self,
                         const csgv_instruction_t *instruction)
{
    const csgv_cp_info_t *cp;

    if (!self->classfile || instruction->operand <= 0 ||
        instruction->operand >= self->classfile->binary->constant_pool_count)
    {
        fprintf(stderr, "csgv: invalid constant pool index %d at pc %u\n",
                instruction->operand, instruction->pc);
        return 1;
    }
    cp = &self->classfile->binary->constant_pool[instruction->operand];
    if (cp->tag == CSGV_CP_INTEGER)
    {
        csgv_slot_t value = {0};

        if (self->sp >= self->stack_size)
        {
            fprintf(stderr, "csgv: operand stack overflow at pc %u\n",
                    instruction->pc);
            return 1;
        }
        value.kind = CSGV_SLOT_INT;
        value.data.i = (int32_t)cp->data.integer;
        self->stack[self->sp++] = value;
    }
    else if (cp->tag == CSGV_CP_CLASS)
    {
        const char *class_name = self->resolve_class(
            self, (uint16_t)instruction->operand);
        csgv_slot_t value = {0};
        uint32_t ref;

        if (!class_name)
        {
            fprintf(stderr, "csgv: invalid class constant #%d at pc %u\n",
                    instruction->operand, instruction->pc);
            return 1;
        }
        ref = self->resolve_class_object(self, class_name);
        if (ref == 0)
        {
            fprintf(stderr,
                    "csgv: cannot resolve class object %s at pc %u\n",
                    class_name, instruction->pc);
            return 1;
        }
        if (self->sp >= self->stack_size)
        {
            fprintf(stderr, "csgv: operand stack overflow at pc %u\n",
                    instruction->pc);
            return 1;
        }
        value.kind = CSGV_SLOT_REF;
        value.data.ref = ref;
        self->stack[self->sp++] = value;
    }
    else
    {
        fprintf(stderr, "csgv: ldc constant tag %u not supported at pc %u\n",
                cp->tag, instruction->pc);
        return 1;
    }
    return 0;
}

/* 执行 aload_0：把 0 号局部变量压栈 */
static int vm_opcode_aload_0(csgv_vm_t *self,
                             const csgv_instruction_t *instruction)
{
    if (self->locals_count <= 0)
    {
        fprintf(stderr, "csgv: invalid local variable index 0 at pc %u\n",
                instruction->pc);
        return 1;
    }
    if (self->sp >= self->stack_size)
    {
        fprintf(stderr, "csgv: operand stack overflow at pc %u\n",
                instruction->pc);
        return 1;
    }
    self->stack[self->sp++] = self->locals[0];
    return 0;
}

/* 执行 invokestatic：解析方法引用、加载目标类、为静态方法建立新栈帧 */
static int vm_opcode_invokestatic(csgv_vm_t *self,
                                  const csgv_instruction_t *instruction)
{
    csgv_method_ref_t ref;
    csgv_classfile_t *owner_classfile;
    const csgv_method_info_t *method;
    csgv_code_info_t *code;
    csgv_slot_t *locals;
    csgv_slot_t *stack;
    csgv_frame_t *resized;
    int arg_slots;

    if (self->resolve_method(self, (uint16_t)instruction->operand, &ref) != 0)
    {
        fprintf(stderr, "csgv: invalid method reference #%d at pc %u\n",
                instruction->operand, instruction->pc);
        return 1;
    }

    owner_classfile = self->load_class(self, ref.owner);
    if (!owner_classfile)
    {
        fprintf(stderr, "csgv: cannot load class %s at pc %u\n", ref.owner,
                instruction->pc);
        return 1;
    }

    method = self->find_method(self, owner_classfile, ref.name,
                               ref.descriptor);
    if (!method || !method->code)
    {
        fprintf(stderr, "csgv: method not found %s.%s%s at pc %u\n", ref.owner,
                ref.name, ref.descriptor, instruction->pc);
        return 1;
    }
    if ((method->access_flags & CSGV_ACC_STATIC) == 0)
    {
        fprintf(stderr, "csgv: method %s.%s%s is not static at pc %u\n",
                ref.owner, ref.name, ref.descriptor, instruction->pc);
        return 1;
    }

    arg_slots = vm_method_arg_slots(ref.descriptor);
    if (arg_slots < 0 || (uint32_t)arg_slots > self->sp)
    {
        fprintf(stderr, "csgv: invalid arguments for %s.%s%s at pc %u\n",
                ref.owner, ref.name, ref.descriptor, instruction->pc);
        return 1;
    }

    code = method->code;
    if ((uint32_t)arg_slots > code->max_locals)
    {
        fprintf(stderr, "csgv: too many arguments for %s.%s%s at pc %u\n",
                ref.owner, ref.name, ref.descriptor, instruction->pc);
        return 1;
    }

    locals = (csgv_slot_t *)calloc(
        code->max_locals ? code->max_locals : 1, sizeof(*locals));
    stack = (csgv_slot_t *)calloc(
        code->max_stack ? code->max_stack : 1, sizeof(*stack));
    if (!locals || !stack)
    {
        free(locals);
        free(stack);
        fprintf(stderr, "csgv: out of memory at pc %u\n", instruction->pc);
        return 1;
    }

    /* 实参按顺序复制到被调方法的局部变量槽 */
    for (int i = 0; i < arg_slots; i++)
    {
        locals[i] = self->stack[self->sp - (uint32_t)arg_slots + (uint32_t)i];
    }
    self->sp -= (uint32_t)arg_slots;

    if (self->frame_count == self->frame_capacity)
    {
        uint32_t capacity = self->frame_capacity ? self->frame_capacity * 2 : 8;

        resized = (csgv_frame_t *)realloc(
            self->frames, capacity * sizeof(*self->frames));
        if (!resized)
        {
            free(locals);
            free(stack);
            fprintf(stderr, "csgv: out of memory at pc %u\n", instruction->pc);
            return 1;
        }
        self->frames = resized;
        self->frame_capacity = capacity;
    }

    /* 保存调用方栈帧 */
    self->frames[self->frame_count].classfile = self->classfile;
    self->frames[self->frame_count].method = self->method;
    self->frames[self->frame_count].pc = self->pc;
    self->frames[self->frame_count].sp = self->sp;
    self->frames[self->frame_count].locals = self->locals;
    self->frames[self->frame_count].locals_count = self->locals_count;
    self->frames[self->frame_count].stack = self->stack;
    self->frames[self->frame_count].stack_size = self->stack_size;
    self->frame_count++;

    /* 切换到被调方法 */
    self->classfile = owner_classfile;
    self->method = (csgv_method_info_t *)method;
    self->locals = locals;
    self->locals_count = code->max_locals;
    self->stack = stack;
    self->stack_size = code->max_stack;
    self->sp = 0;
    self->pc = 0;
    return 0;
}

/* 执行 return：返回调用方并恢复其栈帧 */
static int vm_opcode_return(csgv_vm_t *self,
                            const csgv_instruction_t *instruction)
{
    csgv_frame_t *frame;

    (void)instruction;
    if (self->frame_count == 0)
    {
        /* 入口 main 返回，结束执行 */
        self->pc = self->method->code->code_length;
        return 0;
    }

    frame = &self->frames[--self->frame_count];
    free(self->locals);
    free(self->stack);
    self->classfile = frame->classfile;
    self->method = frame->method;
    self->pc = frame->pc;
    self->sp = frame->sp;
    self->locals = frame->locals;
    self->locals_count = frame->locals_count;
    self->stack = frame->stack;
    self->stack_size = frame->stack_size;
    return 0;
}

/* 执行入口 main 方法 */
static int csgv_vm_run(csgv_vm_t *self)
{
    csgv_instruction_t instruction;

    if (!self || !self->method || !self->method->code)
    {
        return 0;
    }

    csgv_instruction_init(&instruction);

    while (self->method && self->pc < self->method->code->code_length)
    {
        csgv_code_info_t *code = self->method->code;

        /* 将字节码转换为指令结构体 */
        if (instruction.decode(&instruction, code->code, code->code_length,
                               self->pc) != 0)
        {
            fprintf(stderr, "csgv: cannot decode instruction at pc %u\n",
                    self->pc);
            return 1;
        }

        /* 先推进 pc；被调方法切换时会另设 pc */
        self->pc += instruction.length;

        switch (instruction.opcode)
        {
        case CSGV_OP_LDC:
            if (vm_opcode_ldc(self, &instruction) != 0)
            {
                return 1;
            }
            break;
        case CSGV_OP_ALOAD_0:
            if (vm_opcode_aload_0(self, &instruction) != 0)
            {
                return 1;
            }
            break;
        case CSGV_OP_INVOKESTATIC:
            if (vm_opcode_invokestatic(self, &instruction) != 0)
            {
                return 1;
            }
            break;
        case CSGV_OP_RETURN:
            if (vm_opcode_return(self, &instruction) != 0)
            {
                return 1;
            }
            break;
        default:
            fprintf(stderr, "csgv: unsupported opcode %s at pc %u\n",
                    instruction.opcode_name(&instruction, instruction.opcode),
                    instruction.pc);
            return 1;
        }
    }

    return 0;
}

csgv_vm_t *csgv_vm_create(csgv_classfile_t *entry_classfile,
                          csgv_method_info_t *main_method,
                          csgv_jar_file_t *jar)
{
    csgv_vm_t *vm;
    csgv_code_info_t *code;

    if (!entry_classfile || !entry_classfile->binary || !main_method)
    {
        return NULL;
    }

    vm = (csgv_vm_t *)calloc(1, sizeof(*vm));
    if (!vm)
    {
        return NULL;
    }
    vm->classfile = entry_classfile;
    vm->main_method = main_method;
    vm->method = main_method;
    vm->jar = jar;

    /* 按 Code 属性分配局部变量表与操作数栈 */
    code = main_method->code;
    if (code)
    {
        vm->locals_count = code->max_locals;
        vm->stack_size = code->max_stack;
    }
    vm->locals = (csgv_slot_t *)calloc(
        vm->locals_count ? vm->locals_count : 1, sizeof(*vm->locals));
    vm->stack = (csgv_slot_t *)calloc(
        vm->stack_size ? vm->stack_size : 1, sizeof(*vm->stack));
    if (!vm->locals || !vm->stack)
    {
        free(vm->locals);
        free(vm->stack);
        free(vm);
        return NULL;
    }
    vm->pc = 0;
    vm->sp = 0;

    vm->resolve_class = csgv_vm_resolve_class;
    vm->resolve_class_object = csgv_vm_resolve_class_object;
    vm->resolve_method = csgv_vm_resolve_method;
    vm->load_class = csgv_vm_load_class;
    vm->find_method = csgv_vm_find_method;
    vm->run = csgv_vm_run;
    return vm;
}

void csgv_vm_destroy(csgv_vm_t *self)
{
    if (!self)
    {
        return;
    }
    for (uint32_t i = 0; i < self->frame_count; i++)
    {
        free(self->frames[i].locals);
        free(self->frames[i].stack);
    }
    free(self->frames);
    for (uint32_t i = 0; i < self->loaded_count; i++)
    {
        free(self->loaded_classes[i].name);
        csgv_classfile_binary_destroy(self->loaded_classes[i].binary);
        free(self->loaded_classes[i].classfile->full_name);
        mz_free(self->loaded_classes[i].classfile->bytecode);
        free(self->loaded_classes[i].classfile);
    }
    free(self->loaded_classes);
    for (uint32_t i = 0; i < self->class_count; i++)
    {
        free((char *)self->classes[i].name);
    }
    free(self->classes);
    free(self->locals);
    free(self->stack);
    free(self);
}
