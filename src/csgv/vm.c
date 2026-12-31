#include <stdio.h>
#include <stdlib.h>

#include "opcode.h"
#include "vm.h"

/* 执行入口 main 方法 */
static int csgv_vm_run(csgv_vm_t *self)
{
    csgv_code_info_t *code;

    if (!self || !self->main_method || !self->main_method->code)
    {
        return 0;
    }

    code = self->main_method->code;
    fprintf(stdout, "csgv: main method found, code %u bytes\n",
            code->code_length);

    uint32_t pc = 0;
    csgv_instruction_t instruction;

    csgv_instruction_init(&instruction);
    while (pc < code->code_length)
    {
        /* 将字节码转换为指令结构体 */
        if (instruction.decode(&instruction, code->code, code->code_length,
                               pc) != 0)
        {
            fprintf(stderr, "csgv: cannot decode instruction at pc %u\n", pc);
            return 1;
        }

        fprintf(stdout, "  %4u: %s", instruction.pc,
                instruction.opcode_name(&instruction, instruction.opcode));
        if (instruction.length > 1)
        {
            switch (instruction.opcode)
            {
            case CSGV_OP_IFEQ:
            case CSGV_OP_IFNE:
            case CSGV_OP_IFLT:
            case CSGV_OP_IFGE:
            case CSGV_OP_IFGT:
            case CSGV_OP_IFLE:
            case CSGV_OP_IF_ICMPEQ:
            case CSGV_OP_IF_ICMPNE:
            case CSGV_OP_IF_ICMPLT:
            case CSGV_OP_IF_ICMPGE:
            case CSGV_OP_IF_ICMPGT:
            case CSGV_OP_IF_ICMPLE:
            case CSGV_OP_IF_ACMPEQ:
            case CSGV_OP_IF_ACMPNE:
            case CSGV_OP_GOTO:
            case CSGV_OP_JSR:
            case CSGV_OP_IFNULL:
            case CSGV_OP_IFNONNULL:
                fprintf(stdout, " -> %u",
                        (uint32_t)((int32_t)instruction.pc +
                                   instruction.operand));
                break;
            case CSGV_OP_IINC:
                fprintf(stdout, " %d, %d", instruction.operand,
                        instruction.operand2);
                break;
            case CSGV_OP_INVOKEINTERFACE:
            case CSGV_OP_MULTIANEWARRAY:
                fprintf(stdout, " #%d, %d", instruction.operand,
                        instruction.operand2);
                break;
            case CSGV_OP_LDC:
            case CSGV_OP_LDC_W:
            case CSGV_OP_LDC2_W:
            case CSGV_OP_GETSTATIC:
            case CSGV_OP_PUTSTATIC:
            case CSGV_OP_GETFIELD:
            case CSGV_OP_PUTFIELD:
            case CSGV_OP_INVOKEVIRTUAL:
            case CSGV_OP_INVOKESPECIAL:
            case CSGV_OP_INVOKESTATIC:
            case CSGV_OP_INVOKEDYNAMIC:
            case CSGV_OP_NEW:
            case CSGV_OP_ANEWARRAY:
            case CSGV_OP_CHECKCAST:
            case CSGV_OP_INSTANCEOF:
                fprintf(stdout, " #%d", instruction.operand);
                break;
            default:
                fprintf(stdout, " %d", instruction.operand);
                break;
            }
        }
        fputc('\n', stdout);
        pc += instruction.length;
    }

    return 0;
}

csgv_vm_t *csgv_vm_create(csgv_method_info_t *main_method)
{
    csgv_vm_t *vm;
    csgv_code_info_t *code;

    if (!main_method)
    {
        return NULL;
    }

    vm = (csgv_vm_t *)calloc(1, sizeof(*vm));
    if (!vm)
    {
        return NULL;
    }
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
