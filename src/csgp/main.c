#include "csgp.h"
#include <stdio.h>
#include <string.h>

static void usage(const char *prog) {
    fprintf(stderr, "usage: %s [-c] [-v] <ClassFile>\n", prog);
}

int main(int argc, char **argv) {
    const char *path = NULL;
    int show_code = 0;
    int show_verbose = 0;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            usage(argv[0]);
            return 0;
        } else if (strcmp(argv[i], "-c") == 0) {
            show_code = 1;
        } else if (strcmp(argv[i], "-v") == 0) {
            show_verbose = 1;
        } else if (!path) {
            path = argv[i];
        } else {
            usage(argv[0]);
            return 1;
        }
    }

    if (!path) {
        usage(argv[0]);
        return 1;
    }
    return csgp_dump(path, show_code, show_verbose) == 0 ? 0 : 1;
}
