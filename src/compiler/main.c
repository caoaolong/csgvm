#include "compiler.h"
#include <stdio.h>
#include <string.h>

static void usage(const char *prog) {
    fprintf(stderr, "usage: %s <source.java> [-o output.class]\n", prog);
}

int main(int argc, char **argv) {
    const char *src = NULL;
    const char *out = NULL;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            usage(argv[0]);
            return 0;
        } else if (strcmp(argv[i], "-o") == 0) {
            if (i + 1 >= argc) {
                usage(argv[0]);
                return 1;
            }
            out = argv[++i];
        } else if (!src) {
            src = argv[i];
        } else {
            usage(argv[0]);
            return 1;
        }
    }

    if (!src) {
        usage(argv[0]);
        return 1;
    }
    return compile_source_to_class(src, out) == 0 ? 0 : 1;
}
