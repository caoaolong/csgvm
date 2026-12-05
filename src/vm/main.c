#include "vm.h"
#include <stdio.h>
#include <string.h>

static void usage(const char *prog) {
    fprintf(stderr, "usage: %s <Main.class> [--trace]\n", prog);
}

int main(int argc, char **argv) {
    const char *path = NULL;
    int trace = 0;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            usage(argv[0]);
            return 0;
        } else if (strcmp(argv[i], "--trace") == 0 || strcmp(argv[i], "-t") == 0) {
            trace = 1;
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
    return vm_run_class(path, trace) == 0 ? 0 : 1;
}
