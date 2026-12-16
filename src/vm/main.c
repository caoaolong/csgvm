#include "vm.h"
#include <stdio.h>
#include <string.h>

static void usage(const char *prog) {
    fprintf(stderr,
            "usage: %s [-cp classpath] [--trace] <Main.class|Main>\n"
            "  -cp   类路径（目录列表；Windows 用 ';'，Unix 用 ':'）\n",
            prog);
}

int main(int argc, char **argv) {
    const char *path = NULL;
    const char *classpath = NULL;
    int trace = 0;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            usage(argv[0]);
            return 0;
        } else if (strcmp(argv[i], "--trace") == 0 || strcmp(argv[i], "-t") == 0) {
            trace = 1;
        } else if (strcmp(argv[i], "-cp") == 0 || strcmp(argv[i], "-classpath") == 0) {
            if (i + 1 >= argc) {
                usage(argv[0]);
                return 1;
            }
            classpath = argv[++i];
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

    csg_vm_t *vm = csg_vm_create(classpath, trace);
    if (!vm) {
        fprintf(stderr, "csgv: out of memory creating VM\n");
        return 1;
    }

    int rc = vm->run(vm, path);
    vm->destroy(vm);
    return rc == 0 ? 0 : 1;
}
