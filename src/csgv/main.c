#include <stdio.h>
#include <string.h>

static void usage(const char *prog)
{
    fprintf(stderr,
            "usage: %s [-cp classpath] (-jar <app.jar> | <Main.class|Main>)\n"
            "  -cp     类路径\n"
            "  -jar    可执行 jar\n"
            "  --help  显示本帮助\n",
            prog);
}

int main(int argc, char **argv)
{
    const char *classpath = NULL;
    const char *jar_path = NULL;
    const char *entry = NULL;

    for (int i = 1; i < argc; i++)
    {
        if (strcmp(argv[i], "--help") == 0)
        {
            usage(argv[0]);
            return 0;
        }
        else if (strcmp(argv[i], "-cp") == 0 || strcmp(argv[i], "-classpath") == 0)
        {
            if (i + 1 >= argc)
            {
                usage(argv[0]);
                return 1;
            }
            classpath = argv[++i];
        }
        else if (strcmp(argv[i], "-jar") == 0)
        {
            if (i + 1 >= argc || jar_path)
            {
                usage(argv[0]);
                return 1;
            }
            jar_path = argv[++i];
        }
        else if (!entry)
        {
            entry = argv[i];
        }
        else
        {
            usage(argv[0]);
            return 1;
        }
    }

    if ((jar_path && entry) || (!jar_path && !entry))
    {
        usage(argv[0]);
        return 1;
    }

    (void)classpath;
    fprintf(stderr, "csgv: VM runtime is not implemented\n");
    return 1;
}
