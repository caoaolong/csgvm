#include <stdio.h>
#include <string.h>

static void usage(const char *prog)
{
    fprintf(stderr,
            "usage: %s [-cp classpath] [-o output.jar] <Input...>\n"
            "  -cp     类路径\n"
            "  -o      输出 jar 路径\n"
            "  --help  显示本帮助\n",
            prog);
}

int main(int argc, char **argv)
{
    const char *classpath = NULL;
    const char *output = NULL;
    int input_count = 0;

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
        else if (strcmp(argv[i], "-o") == 0)
        {
            if (i + 1 >= argc)
            {
                usage(argv[0]);
                return 1;
            }
            output = argv[++i];
        }
        else
        {
            input_count++;
        }
    }

    if (input_count == 0)
    {
        usage(argv[0]);
        return 1;
    }

    (void)classpath;
    (void)output;
    fprintf(stderr, "csgz: packager is not implemented\n");
    return 1;
}
