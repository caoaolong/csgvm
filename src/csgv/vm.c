#include <stdio.h>
#include <stdlib.h>

#include "opcode.h"
#include "vm.h"

/* 解析常量池中的 Class 条目，返回类名（失败返回 NULL） */
static const char *csgv_vm_resolve_class(csgv_vm_t *self, uint16_t index)
{
    if (!self || !self->binary || index == 0 ||
        index >= self->binary->constant_pool_count)
    {
        return NULL;
    }
    return csgv_classfile_binary_class_name(self->binary, index);
}

/* 执行 ldc：从常量池取常量并压栈 */
static int vm_opcode_ldc(csgv_vm_t *self,
                         const csgv_instruction_t *instruction)
{
    const csgv_cp_info_t *cp;

    if (!self->binary || instruction->operand <= 0 ||
        instruction->operand >= self->binary->constant_pool_count)
    {
        fprintf(stderr, "csgv: invalid constant pool index %d at pc %u\n",
                instruction->operand, instruction->pc);
        return 1;
    }
    cp = &self->binary->constant_pool[instruction->operand];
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

        if (!class_name)
        {
            fprintf(stderr, "csgv: invalid class constant #%d at pc %u\n",
                    instruction->operand, instruction->pc);
            return 1;
        }
        fprintf(stderr, "csgv: ldc class %s not supported yet at pc %u\n",
                class_name, instruction->pc);
        return 1;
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

/* 执行入口 main 方法 */
static int csgv_vm_run(csgv_vm_t *self)
{
    csgv_code_info_t *code;
    csgv_instruction_t instruction;

    if (!self || !self->main_method || !self->main_method->code)
    {
        return 0;
    }

    code = self->main_method->code;
    csgv_instruction_init(&instruction);

    while (self->pc < code->code_length)
    {
        /* 将字节码转换为指令结构体 */
        if (instruction.decode(&instruction, code->code, code->code_length,
                               self->pc) != 0)
        {
            fprintf(stderr, "csgv: cannot decode instruction at pc %u\n",
                    self->pc);
            return 1;
        }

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
        default:
            fprintf(stderr, "csgv: unsupported opcode %s at pc %u\n",
                    instruction.opcode_name(&instruction, instruction.opcode),
                    instruction.pc);
            return 1;
        }

        self->pc += instruction.length;
    }

    return 0;
}

csgv_vm_t *csgv_vm_create(const csgv_classfile_binary_t *entry_binary,
                          csgv_method_info_t *main_method)
{
    csgv_vm_t *vm;
    csgv_code_info_t *code;

    if (!entry_binary || !main_method)
    {
        return NULL;
    }

    vm = (csgv_vm_t *)calloc(1, sizeof(*vm));
    if (!vm)
    {
        return NULL;
    }
    vm->binary = entry_binary;
    vm->main_method = main_method;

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
    vm->run = csgv_vm_run;
    return vm;
}

void csgv_vm_destroy(csgv_vm_t *self)
{
    if (!self)
    {
        return;
    }
    free(self->locals);
    free(self->stack);
    free(self);
}
