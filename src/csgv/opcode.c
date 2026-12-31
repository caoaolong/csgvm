#include "opcode.h"

static const char *const csgv_opcode_names[] = {
    "nop",
    "aconst_null",
    "iconst_m1",
    "iconst_0",
    "iconst_1",
    "iconst_2",
    "iconst_3",
    "iconst_4",
    "iconst_5",
    "lconst_0",
    "lconst_1",
    "fconst_0",
    "fconst_1",
    "fconst_2",
    "dconst_0",
    "dconst_1",
    "bipush",
    "sipush",
    "ldc",
    "ldc_w",
    "ldc2_w",
    "iload",
    "lload",
    "fload",
    "dload",
    "aload",
    "iload_0",
    "iload_1",
    "iload_2",
    "iload_3",
    "lload_0",
    "lload_1",
    "lload_2",
    "lload_3",
    "fload_0",
    "fload_1",
    "fload_2",
    "fload_3",
    "dload_0",
    "dload_1",
    "dload_2",
    "dload_3",
    "aload_0",
    "aload_1",
    "aload_2",
    "aload_3",
    "iaload",
    "laload",
    "faload",
    "daload",
    "aaload",
    "baload",
    "caload",
    "saload",
    "istore",
    "lstore",
    "fstore",
    "dstore",
    "astore",
    "istore_0",
    "istore_1",
    "istore_2",
    "istore_3",
    "lstore_0",
    "lstore_1",
    "lstore_2",
    "lstore_3",
    "fstore_0",
    "fstore_1",
    "fstore_2",
    "fstore_3",
    "dstore_0",
    "dstore_1",
    "dstore_2",
    "dstore_3",
    "astore_0",
    "astore_1",
    "astore_2",
    "astore_3",
    "iastore",
    "lastore",
    "fastore",
    "dastore",
    "aastore",
    "bastore",
    "castore",
    "sastore",
    "pop",
    "pop2",
    "dup",
    "dup_x1",
    "dup_x2",
    "dup2",
    "dup2_x1",
    "dup2_x2",
    "swap",
    "iadd",
    "ladd",
    "fadd",
    "dadd",
    "isub",
    "lsub",
    "fsub",
    "dsub",
    "imul",
    "lmul",
    "fmul",
    "dmul",
    "idiv",
    "ldiv",
    "fdiv",
    "ddiv",
    "irem",
    "lrem",
    "frem",
    "drem",
    "ineg",
    "lneg",
    "fneg",
    "dneg",
    "ishl",
    "lshl",
    "ishr",
    "lshr",
    "iushr",
    "lushr",
    "iand",
    "land",
    "ior",
    "lor",
    "ixor",
    "lxor",
    "iinc",
    "i2l",
    "i2f",
    "i2d",
    "l2i",
    "l2f",
    "l2d",
    "f2i",
    "f2l",
    "f2d",
    "d2i",
    "d2l",
    "d2f",
    "i2b",
    "i2c",
    "i2s",
    "lcmp",
    "fcmpl",
    "fcmpg",
    "dcmpl",
    "dcmpg",
    "ifeq",
    "ifne",
    "iflt",
    "ifge",
    "ifgt",
    "ifle",
    "if_icmpeq",
    "if_icmpne",
    "if_icmplt",
    "if_icmpge",
    "if_icmpgt",
    "if_icmple",
    "if_acmpeq",
    "if_acmpne",
    "goto",
    "jsr",
    "ret",
    "tableswitch",
    "lookupswitch",
    "ireturn",
    "lreturn",
    "freturn",
    "dreturn",
    "areturn",
    "return",
    "getstatic",
    "putstatic",
    "getfield",
    "putfield",
    "invokevirtual",
    "invokespecial",
    "invokestatic",
    "invokeinterface",
    "invokedynamic",
    "new",
    "newarray",
    "anewarray",
    "arraylength",
    "athrow",
    "checkcast",
    "instanceof",
    "monitorenter",
    "monitorexit",
    "wide",
    "multianewarray",
    "ifnull",
    "ifnonnull",
    "goto_w",
    "jsr_w",
};

_Static_assert(sizeof(csgv_opcode_names) / sizeof(csgv_opcode_names[0]) ==
                   CSGV_OP_JSR_W + 1,
               "opcode name table size mismatch");

static const char *csgv_opcode_name(csgv_instruction_t *self,
                                    csgv_opcode_t opcode)
{
    (void)self;
    if ((unsigned int)opcode >=
        sizeof(csgv_opcode_names) / sizeof(csgv_opcode_names[0]))
    {
        return "unknown";
    }
    return csgv_opcode_names[opcode];
}

static uint16_t csgv_read_u2(const unsigned char *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static int16_t csgv_read_s2(const unsigned char *p)
{
    return (int16_t)csgv_read_u2(p);
}

static int32_t csgv_read_s4(const unsigned char *p)
{
    return (int32_t)(((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
                     ((uint32_t)p[2] << 8) | p[3]);
}

static int csgv_instruction_decode(csgv_instruction_t *self,
                                   const unsigned char *code,
                                   size_t code_length, uint32_t pc)
{
    uint8_t opcode;
    uint32_t length = 1;
    int32_t operand = 0;
    int32_t operand2 = 0;

    if (!code || !self || pc >= code_length)
    {
        return -1;
    }

    opcode = code[pc];
    if (opcode > CSGV_OP_JSR_W)
    {
        return -1;
    }

    switch (opcode)
    {
    case CSGV_OP_BIPUSH:
    case CSGV_OP_LDC:
    case CSGV_OP_ILOAD:
    case CSGV_OP_LLOAD:
    case CSGV_OP_FLOAD:
    case CSGV_OP_DLOAD:
    case CSGV_OP_ALOAD:
    case CSGV_OP_ISTORE:
    case CSGV_OP_LSTORE:
    case CSGV_OP_FSTORE:
    case CSGV_OP_DSTORE:
    case CSGV_OP_ASTORE:
    case CSGV_OP_RET:
    case CSGV_OP_NEWARRAY:
        length = 2;
        break;
    case CSGV_OP_SIPUSH:
    case CSGV_OP_LDC_W:
    case CSGV_OP_LDC2_W:
    case CSGV_OP_GETSTATIC:
    case CSGV_OP_PUTSTATIC:
    case CSGV_OP_GETFIELD:
    case CSGV_OP_PUTFIELD:
    case CSGV_OP_INVOKEVIRTUAL:
    case CSGV_OP_INVOKESPECIAL:
    case CSGV_OP_INVOKESTATIC:
    case CSGV_OP_NEW:
    case CSGV_OP_ANEWARRAY:
    case CSGV_OP_CHECKCAST:
    case CSGV_OP_INSTANCEOF:
    case CSGV_OP_IINC:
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
        length = 3;
        break;
    case CSGV_OP_MULTIANEWARRAY:
        length = 4;
        break;
    case CSGV_OP_INVOKEINTERFACE:
    case CSGV_OP_INVOKEDYNAMIC:
    case CSGV_OP_GOTO_W:
    case CSGV_OP_JSR_W:
        length = 5;
        break;
    case CSGV_OP_TABLESWITCH:
    case CSGV_OP_LOOKUPSWITCH:
    case CSGV_OP_WIDE:
        return -1;
    default:
        break;
    }

    if ((size_t)pc + length > code_length)
    {
        return -1;
    }

    switch (opcode)
    {
    case CSGV_OP_BIPUSH:
        operand = (int8_t)code[pc + 1];
        break;
    case CSGV_OP_LDC:
    case CSGV_OP_ILOAD:
    case CSGV_OP_LLOAD:
    case CSGV_OP_FLOAD:
    case CSGV_OP_DLOAD:
    case CSGV_OP_ALOAD:
    case CSGV_OP_ISTORE:
    case CSGV_OP_LSTORE:
    case CSGV_OP_FSTORE:
    case CSGV_OP_DSTORE:
    case CSGV_OP_ASTORE:
    case CSGV_OP_RET:
    case CSGV_OP_NEWARRAY:
        operand = code[pc + 1];
        break;
    case CSGV_OP_SIPUSH:
        operand = csgv_read_s2(code + pc + 1);
        break;
    case CSGV_OP_LDC_W:
    case CSGV_OP_LDC2_W:
    case CSGV_OP_GETSTATIC:
    case CSGV_OP_PUTSTATIC:
    case CSGV_OP_GETFIELD:
    case CSGV_OP_PUTFIELD:
    case CSGV_OP_INVOKEVIRTUAL:
    case CSGV_OP_INVOKESPECIAL:
    case CSGV_OP_INVOKESTATIC:
    case CSGV_OP_NEW:
    case CSGV_OP_ANEWARRAY:
    case CSGV_OP_CHECKCAST:
    case CSGV_OP_INSTANCEOF:
        operand = csgv_read_u2(code + pc + 1);
        break;
    case CSGV_OP_IINC:
        operand = code[pc + 1];
        operand2 = (int8_t)code[pc + 2];
        break;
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
        operand = csgv_read_s2(code + pc + 1);
        break;
    case CSGV_OP_INVOKEINTERFACE:
        operand = csgv_read_u2(code + pc + 1);
        operand2 = code[pc + 3];
        break;
    case CSGV_OP_INVOKEDYNAMIC:
    case CSGV_OP_GOTO_W:
    case CSGV_OP_JSR_W:
        operand = csgv_read_s4(code + pc + 1);
        break;
    case CSGV_OP_MULTIANEWARRAY:
        operand = csgv_read_u2(code + pc + 1);
        operand2 = code[pc + 3];
        break;
    default:
        break;
    }

    self->pc = pc;
    self->opcode = (csgv_opcode_t)opcode;
    self->length = length;
    self->operand = operand;
    self->operand2 = operand2;
    return 0;
}

void csgv_instruction_init(csgv_instruction_t *self)
{
    if (!self)
    {
        return;
    }
    self->pc = 0;
    self->opcode = (csgv_opcode_t)0;
    self->length = 0;
    self->operand = 0;
    self->operand2 = 0;
    self->decode = csgv_instruction_decode;
    self->opcode_name = csgv_opcode_name;
}
