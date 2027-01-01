#include <stdio.h>
#include <stdlib.h>

#include "opcode.h"
#include "vm.h"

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
        case CSGV_OP_LDC: /* ldc */
        {
            const csgv_cp_info_t *cp;

            if (!self->binary || instruction.operand <= 0 ||
                instruction.operand >= self->binary->constant_pool_count)
            {
                fprintf(stderr,
                        "csgv: invalid constant pool index %d at pc %u\n",
                        instruction.operand, instruction.pc);
                return 1;
            }
            cp = &self->binary->constant_pool[instruction.operand];
            if (cp->tag == CSGV_CP_INTEGER)
            {
                if (self->sp >= self->stack_size)
                {
                    fprintf(stderr, "csgv: operand stack overflow at pc %u\n",
                            instruction.pc);
                    return 1;
                }
                self->stack[self->sp++] = (int32_t)cp->data.integer;
            }
            else
            {
                fprintf(stderr,
                        "csgv: ldc constant tag %u not supported at pc %u\n",
                        cp->tag, instruction.pc);
                return 1;
            }
            break;
        }
        case CSGV_OP_ALOAD_0:
        {
            if (self->locals_count <= 0)
            {
                fprintf(stderr,
                        "csgv: invalid local variable index 0 at pc %u\n",
                        instruction.pc);
                return 1;
            }
            if (self->sp >= self->stack_size)
            {
                fprintf(stderr, "csgv: operand stack overflow at pc %u\n",
                        instruction.pc);
                return 1;
            }
            self->stack[self->sp++] = self->locals[0];
            break;
        }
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
    vm->locals = (int32_t *)calloc(
        vm->locals_count ? vm->locals_count : 1, sizeof(*vm->locals));
    vm->stack = (int32_t *)calloc(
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
