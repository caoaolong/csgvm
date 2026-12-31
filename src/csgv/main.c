#include <stdio.h>
#include <stdlib.h>

#include "argparse.h"
#include "jar_file.h"
#include "opcode.h"

struct csgv_cli
{
    /* classpath for java */
    const char *classpath;

    /* jar file */
    const char *jar_path;
    /* main class */
    const char *entry;

    /* jar 启动环境 */
    csgv_jar_file_t *jar_env;

    /* 入口类字节码 */
    csgv_classfile_t *entry_classfile;
    /* 入口类解析结果 */
    csgv_classfile_binary_t *entry_binary;
    /* 入口类 main 方法 */
    csgv_method_info_t *main_method;

    /* 命令行参数解析 */
    int (*parse)(struct csgv_cli *self, int argc, char **argv);

    /* 准备 -jar 启动模式 */
    int (*prepare_for_jar)(struct csgv_cli *self);

    /* 准备 -cp 启动模式 */
    int (*prepare_for_cp)(struct csgv_cli *self);
};

static const char *const csgv_usages[] = {
    "csgv [options] (-jar <app.jar> | <Main.class>)",
    "csgv [options] -cp <classpath> (-jar <app.jar> | <Main.class>)",
    NULL,
};

/* 解析命令行 */
static int csgv_cli_parse(struct csgv_cli *self, int argc, char **argv)
{
    struct argparse_option options[] = {
        OPT_STRING('\0', "jar", &self->jar_path,
                   "可执行 jar 文件", NULL, 0, OPT_SINGLE_DASH),
        OPT_STRING('\0', "cp", &self->classpath,
                   "类路径", NULL, 0, OPT_SINGLE_DASH),
        OPT_HELP(),
        OPT_END(),
    };
    struct argparse argparse;
    int remaining;

    argparse_init(&argparse, options, csgv_usages, 0);
    argparse_describe(&argparse, "\nJava 17 运行时命令行参数：", NULL);
    remaining = argparse_parse(&argparse, argc, (const char **)argv);

    if (self->jar_path)
    {
        if (remaining != 0)
        {
            fprintf(stderr, "csgv: 使用 -jar 时不能再指定主类\n");
            argparse_usage(&argparse);
            return 1;
        }
    }
    else if (remaining == 1)
    {
        self->entry = argv[0];
    }
    else if (remaining == 0)
    {
        fprintf(stderr, "csgv: 需要指定 -jar <app.jar> 或主类\n");
        argparse_usage(&argparse);
        return 1;
    }
    else
    {
        fprintf(stderr, "csgv: 只能指定一个主类\n");
        argparse_usage(&argparse);
        return 1;
    }

    return 0;
}

/* 准备 -jar 启动模式 */
static int prepare_for_jar(struct csgv_cli *self)
{
    /* 创建jar环境 */
    csgv_jar_file_t *env = csgv_jar_env_create(self->jar_path);

    if (!env)
    {
        fprintf(stderr, "csgv: jar not found: %s\n", self->jar_path);
        return 1;
    }

    /* 解析 jar 文件 */
    if (env->prepare(env) != 0)
    {
        fprintf(stderr, "csgv: cannot read META-INF/MANIFEST.MF from jar: %s\n",
                self->jar_path);
        csgv_jar_env_destroy(env);
        return 1;
    }

    /* 创建入口类文件 */
    self->entry_classfile = env->create_classfile(env, env->main_class);
    if (!self->entry_classfile)
    {
        fprintf(stderr, "csgv: cannot read entry class %s from jar: %s\n",
                env->main_class, self->jar_path);
        csgv_jar_env_destroy(env);
        return 1;
    }

    /* log: 入口类文件的路径 */
    fprintf(stdout, "csgv: entry class BOOT-INF/classes/");
    for (const char *p = env->main_class; *p; p++)
    {
        fputc(*p == '.' ? '/' : *p, stdout);
    }
    fprintf(stdout, ".class (%zu bytes)\n", self->entry_classfile->bytecode_size);

    /* 解析入口类 */
    self->entry_binary = self->entry_classfile->parse(self->entry_classfile);
    if (!self->entry_binary)
    {
        fprintf(stderr, "csgv: cannot parse entry class %s from jar: %s\n",
                env->main_class, self->jar_path);
        free(self->entry_classfile->full_name);
        mz_free(self->entry_classfile->bytecode);
        free(self->entry_classfile);
        self->entry_classfile = NULL;
        csgv_jar_env_destroy(env);
        return 1;
    }

    self->main_method = csgv_classfile_binary_find_main(self->entry_binary);
    if (!self->main_method)
    {
        fprintf(stderr, "csgv: main method not found in entry class %s\n",
                env->main_class);
        csgv_classfile_binary_destroy(self->entry_binary);
        self->entry_binary = NULL;
        free(self->entry_classfile->full_name);
        mz_free(self->entry_classfile->bytecode);
        free(self->entry_classfile);
        self->entry_classfile = NULL;
        csgv_jar_env_destroy(env);
        return 1;
    }

    if (self->main_method->code)
    {
        csgv_code_info_t *code = self->main_method->code;
        uint32_t pc = 0;
        csgv_instruction_t instruction;

        fprintf(stdout, "csgv: main method found, code %u bytes\n",
                code->code_length);
        while (pc < code->code_length)
        {
            if (csgv_instruction_decode(code->code, code->code_length, pc,
                                        &instruction) != 0)
            {
                fprintf(stderr, "csgv: cannot decode instruction at pc %u\n",
                        pc);
                break;
            }

            fprintf(stdout, "  %4u: %s", instruction.pc,
                    csgv_opcode_name(instruction.opcode));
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
    }

    self->jar_env = env;
    self->entry = env->main_class;
    return 0;
}

/* 准备 -cp 启动模式 */
static int prepare_for_cp(struct csgv_cli *self)
{
    if (!self->classpath || self->classpath[0] == '\0')
    {
        self->classpath = ".";
    }

    /* TODO: 根据 classpath 和 entry 初始化类加载器。 */
    return 0;
}

int main(int argc, char **argv)
{
    struct csgv_cli cli = {
        NULL,
        NULL,
        NULL,
        NULL,
        NULL,
        NULL,
        NULL,
        csgv_cli_parse,
        prepare_for_jar,
        prepare_for_cp,
    };
    int rc;

    if (cli.parse(&cli, argc, argv) != 0)
    {
        return 1;
    }

    if (cli.jar_path)
    {
        if (cli.prepare_for_jar(&cli) != 0)
        {
            return 1;
        }
    }
    else
    {
        if (cli.prepare_for_cp(&cli) != 0)
        {
            return 1;
        }
    }

    fprintf(stderr, "csgv: VM runtime is not implemented\n");
    rc = 1;
    csgv_classfile_binary_destroy(cli.entry_binary);
    if (cli.entry_classfile)
    {
        free(cli.entry_classfile->full_name);
        mz_free(cli.entry_classfile->bytecode);
        free(cli.entry_classfile);
    }
    csgv_jar_env_destroy(cli.jar_env);
    return rc;
}
