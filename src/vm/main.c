#include "vm.h"
#include "loader.h"
#include "cl_manifest.h"
#include "prof.h"
#include <stdio.h>
#include <string.h>

static void usage(const char *prog)
{
    fprintf(stderr,
            "usage: %s [-cp classpath] [--trace] (-jar <app.jar> | <Main.class|Main>)\n"
            "  -cp   类路径（目录列表；Windows 用 ';'，Unix 用 ':'）\n"
            "  -jar  可执行 jar（读取 META-INF/MANIFEST.MF 的 Main-Class/Start-Class）\n",
            prog);
}

int main(int argc, char **argv)
{
    const char *path = NULL;
    const char *jar_path = NULL;
    const char *classpath = NULL;
    int trace = 0;

    for (int i = 1; i < argc; i++)
    {
        if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0)
        {
            usage(argv[0]);
            return 0;
        }
        else if (strcmp(argv[i], "--trace") == 0 || strcmp(argv[i], "-t") == 0)
        {
            trace = 1;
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
        else if (!path)
        {
            path = argv[i];
        }
        else
        {
            usage(argv[0]);
            return 1;
        }
    }

    if ((jar_path && path) || (!jar_path && !path))
    {
        usage(argv[0]);
        return 1;
    }

    char cp_buf[8192];
    const char *run_cp = classpath;
    const char *run_entry = path;
    ClManifest *mf = NULL;

    /* 处理jar文件路径 */
    if (jar_path)
    {
        mf = cl_manifest_create();
        if (!mf)
        {
            fprintf(stderr, "csgv: out of memory\n");
            return 1;
        }
        FILE *jf = fopen(jar_path, "rb");
        if (!jf)
        {
            fprintf(stderr, "csgv: jar not found: %s\n", jar_path);
            return 1;
        }
        fclose(jf);
        /* 读取META-INF/MANIFEST.MF */
        if (mf->read(mf, jar_path) != 0)
        {
            fprintf(stderr, "csgv: cannot read META-INF/MANIFEST.MF from jar: %s\n", jar_path);
            mf->destroy(mf);
            return 1;
        }
        /* 识别主类 */
        const char *main_class = mf->main_class;
        if (mf->start_class && mf->start_class[0] &&
            (!main_class || !main_class[0] ||
             strstr(main_class, "org.springframework.boot.loader") != NULL))
        {
            main_class = mf->start_class;
        }
        if (!main_class || !main_class[0])
        {
            fprintf(stderr, "csgv: no Main-Class (or Start-Class) in manifest: %s\n", jar_path);
            mf->destroy(mf);
            return 1;
        }
        int n;

        /* 拼接classpath */
        if (classpath && classpath[0])
        {
            n = snprintf(cp_buf, sizeof(cp_buf), "%s;%s", jar_path, classpath);
        }
        else
        {
            n = snprintf(cp_buf, sizeof(cp_buf), "%s", jar_path);
        }
        if (n <= 0 || (size_t)n >= sizeof(cp_buf))
        {
            fprintf(stderr, "csgv: classpath too long for jar: %s\n", jar_path);
            mf->destroy(mf);
            return 1;
        }
        run_cp = cp_buf;
        run_entry = main_class;
    }

    csg_vm_t *vm = csg_vm_create(run_cp, trace);
    if (!vm)
    {
        fprintf(stderr, "csgv: cannot create VM / class loader\n");
        cl_bootstrap_print_summary();
        if (mf)
            mf->destroy(mf);
        return 1;
    }
    if (prof_enabled())
        prof_mark("vm created (loader+bootstrap ready)");
    /* 发现并缓存 Bootstrap 类库路径 */
    cl_bootstrap_ensure();
    int is_boot_jar = jar_path && mf &&
                      ((mf->start_class && mf->start_class[0]) ||
                       (mf->main_class && strstr(mf->main_class, "org.springframework.boot.loader") != NULL));
    if (is_boot_jar && strcmp(cl_bootstrap_mode(), "jdk17") != 0)
    {
        fprintf(stderr, "csgv: warning: Spring Boot jar requires JDK17 platform classes, but bootstrap mode is '%s' (%s). "
                        "Put JDK17 classes in rt.\n",
                cl_bootstrap_mode(), cl_bootstrap_source());
    }

    if (prof_enabled())
        prof_mark("main entry start");
    int rc = vm->run(vm, run_entry);
    if (prof_enabled())
        prof_mark("main entry returned");
    vm->destroy(vm);
    if (mf)
        mf->destroy(mf);
    if (rc != 0)
        cl_bootstrap_print_summary();
    return rc == 0 ? 0 : 1;
}