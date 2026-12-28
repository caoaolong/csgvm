#include "vm_internal.h"

static int special_special_call(const char *o, const char *name) {
    if (!o) return 1;
    if (strcmp(o, "java/net/InetSocketAddress") == 0) return 1;
    if (strcmp(o, "java/util/Base64$Encoder") == 0 && name && strcmp(name, "encodeBlock") == 0) return 1;
    if (strcmp(o, "org/springframework/boot/web/embedded/tomcat/TomcatWebServer") == 0 &&
        name && strcmp(name, "getContextPath") == 0) return 1;
    if (strcmp(o, "org/springframework/boot/SpringApplication") == 0 &&
        name && strcmp(name, "deduceMainApplicationClass") == 0) return 1;
    return 0;
}

static int static_special_call(const char *o, const char *name) {
    if (!o) return 1;
    if (name && strcmp(name, "currentThread") == 0) return 1;
    if (strcmp(o, "java/lang/StringLatin1") == 0) {
        return name && (strcmp(name, "replace") == 0 || strcmp(name, "canEncode") == 0 ||
                        strcmp(name, "hashCode") == 0 || strcmp(name, "equals") == 0 ||
                        strcmp(name, "charAt") == 0 || strcmp(name, "inflate") == 0 ||
                        strcmp(name, "toUpperCase") == 0 || strcmp(name, "toLowerCase") == 0 ||
                        strcmp(name, "indexOf") == 0 || strcmp(name, "lastIndexOf") == 0 ||
                        strcmp(name, "compareTo") == 0);
    }
    if (strcmp(o, "java/lang/StringUTF16") == 0) {
        return name && strcmp(name, "compress") == 0;
    }
    if (strcmp(o, "java/lang/StringCoding") == 0) {
        return name && strcmp(name, "hasNegatives") == 0;
    }
    if (strcmp(o, "java/util/concurrent/ConcurrentHashMap") == 0) {
        return name && (strcmp(name, "spread") == 0 || strcmp(name, "tabAt") == 0 ||
                        strcmp(name, "casTabAt") == 0 || strcmp(name, "setTabAt") == 0);
    }
    switch (o[0]) {
        case 'j': {
            if (strncmp(o, "java/net/Inet", 13) == 0) return 1;
            static const char *const jnames[] = {
                "java/lang/Class", "java/lang/ClassLoader", "java/lang/ModuleLayer",
                "java/lang/System", "java/lang/Thread", "java/lang/invoke/MethodHandles",
                "java/lang/management/ManagementFactory", "java/lang/module/ModuleFinder",
                "java/lang/reflect/Array", "java/lang/reflect/Proxy",
                "java/net/NetworkInterface", "java/nio/channels/Selector",
                "java/nio/channels/ServerSocketChannel", "java/nio/channels/SocketChannel",
                "java/nio/file/Files", "java/time/ZoneId", "java/util/ResourceBundle",
                "java/util/ServiceLoader",
                "java/util/concurrent/atomic/AtomicIntegerFieldUpdater",
                "java/util/concurrent/atomic/AtomicLongFieldUpdater",
                "java/util/concurrent/atomic/AtomicReferenceFieldUpdater",
                "java/util/concurrent/locks/LockSupport", "java/util/logging/Logger",
                "jdk/internal/access/SharedSecrets", "jdk/internal/loader/BootLoader",
                "jdk/internal/misc/Unsafe", "jdk/internal/misc/VM",
                "jdk/internal/reflect/Reflection"
            };
            return cp_name_in(o, jnames, sizeof(jnames) / sizeof(jnames[0]));
        }
        case 's':
            return strcmp(o, "sun/security/action/GetPropertyAction") == 0 ||
                   (strcmp(o, "sun/util/locale/provider/TimeZoneNameUtility") == 0 &&
                    name && strcmp(name, "loadZoneStrings") == 0);
        case 'o': {
            static const char *const onames[] = {
                "org/slf4j/LoggerFactory",
                "org/springframework/context/annotation/ConfigurationClassUtils",
                "org/springframework/boot/WebApplicationType",
                "org/springframework/core/io/support/SpringFactoriesLoader",
                "org/springframework/core/NativeDetector",
                "org/springframework/cloud/bootstrap/encrypt/TextEncryptorUtils",
                "org/apache/tomcat/util/res/StringManager",
                "org/apache/naming/StringManager",
                "org/apache/juli/logging/LogFactory"
            };
            return cp_name_in(o, onames, sizeof(onames) / sizeof(onames[0]));
        }
        default:
            return 0;
    }
}

static int iface_special_call(const char *o) {
    if (!o) return 1;
    switch (o[0]) {
        case 'j':
            if (strncmp(o, "java/nio/channels/", 18) == 0 ||
                strncmp(o, "java/lang/management/", 21) == 0) return 1;
            if (strstr(o, "MXBean") != NULL) return 1;
            {
                static const char *const jnames[] = {
                    "java/lang/System$Logger",
                    "java/lang/module/ModuleFinder",
                    "java/util/concurrent/Executor",
                    "jdk/internal/access/JavaLangAccess",
                    "jdk/internal/access/JavaLangRefAccess"
                };
                return cp_name_in(o, jnames, sizeof(jnames) / sizeof(jnames[0]));
            }
        case 'o':
            if (strncmp(o, "org/apache/juli/logging/", 24) == 0) return 1;
            {
                static const char *const onames[] = {
                    "org/apache/catalina/Wrapper",
                    "org/apache/commons/logging/Log",
                    "org/springframework/boot/autoconfigure/AutoConfigurationImportFilter",
                    "org/springframework/boot/autoconfigure/template/TemplateAvailabilityProvider",
                    "org/springframework/core/io/support/ResourcePatternResolver",
                    "org/springframework/core/io/Resource",
                    "org/springframework/core/io/ClassPathResource",
                    "org/springframework/core/io/InputStreamSource"
                };
                return cp_name_in(o, onames, sizeof(onames) / sizeof(onames[0]));
            }
        default:
            return strstr(o, "MXBean") != NULL;
    }
}

/* invokeinterface 慢路径预计算 tag：按 (owner,name,desc,argc) 首次命中后直跳分支，
   后续调用不再从链首逐条 strcmp/strncmp。 */
#define IFST_MGMT_BEAN   41
#define IFST_SYS_LOGGER  42
/* slow_tag 高 16 位保存“该 owner 已确认不属于某分支”的负缓存位；低 16 位是命中分支号。 */
#define IFST_BRANCH_MASK 0xFFFF
#define IFST_NEG_LOGGER  0x10000
#define IFST_NEG_MGMT    0x20000

int vm_invokespecial_slow(Vm *vm, Frame *f, uint16_t idx, CpMethodRes *_mres, uint32_t at) {
    do {
                f->pc += 2;
                const char *desc = NULL;
                const char *name = ref_full(f->clazz, idx, &desc);
                const char *owner = cf_ref_class_name(f->clazz, idx);
                if (!name || !desc || !owner) {
                    fprintf(stderr, "csgv: bad invokespecial constant\n");
                    return exec_fail_dbg(vm, __LINE__);
                }
                if (strcmp(owner, "java/util/Base64$Encoder") == 0 &&
                    strcmp(name, "encodeBlock") == 0 &&
                    strcmp(desc, "([BII[BIZ)V") == 0) {
                    if (base64_encode_block_fast(vm, f) > 0) {
                        if (_mres) { _mres->argc = 6; _mres->fast_tag = 4; if (_mres->state == 0) _mres->state = 2; }
                        break;
                    }
                }
                if (getenv("CSG_DEBUG_TOMCAT") &&
                    (strstr(owner, "org/apache/catalina") || strstr(owner, "org/springframework/boot/tomcat")) &&
                    strcmp(name, "<init>") == 0) {
                    fprintf(stderr, "[tomcat-i] %s.<init>%s\n", owner, desc);
                    fflush(stderr);
                }
                                /* 曾为 /hello 文本响应跳过 Jackson 转换器构造，导致 getSupportedMediaTypes()
                   返回 null 并在 WebMvc getDefaultMediaTypes 中 NPE；现已移除，按真实构造执行。 */
                if (strcmp(owner, "java/net/InetSocketAddress") == 0 &&
                    strcmp(name, "<init>") == 0) {
                    int _slots = desc_arg_slots(desc);
                    int _port = 0;
                    char _types[16];
                    int _n = desc_arg_types(desc, _types, 16);
                    if (_n >= 1) {
                        if (_types[_n - 1] == 'I') {
                            Value _pv = f->stack[f->sp - 1];
                            _port = (int)_pv.data;
                        } else if (_n >= 2 && _types[_n - 2] == 'I') {
                            Value _pv = f->stack[f->sp - 2];
                            _port = (int)_pv.data;
                        }
                    }
                    Value _rv = f->stack[f->sp - 1 - _slots];
                    if (getenv("CSG_DEBUG_ISA")) { Value _tv = f->stack[f->sp - _slots]; fprintf(stderr, "[isa-ctor] %s sp=%d slots=%d n=%d types=%.8s rv=(k%d,d%d) a0=(k%d,d%d)\\n", desc, f->sp, _slots, _n, _types, _rv.kind, _rv.data, _tv.kind, _tv.data); }
                    if (_rv.kind == VAL_REF) {
                        Obj *_ao = heap_get(vm, _rv.data);
                        if (_ao) {
                            _ao->native_fd = _port;
                            _ao->native_aux = _port;
                            _ao->native_handle = -1;
                            _ao->length = 0;
                            if (_n >= 1 && (_types[0] == 'L' || _types[0] == '[')) {
                                Value _av = f->stack[f->sp - _slots];
                                if (_av.kind == VAL_REF) {
                                    Obj *_a0 = heap_get(vm, _av.data);
                                    if (_a0 && _a0->inst_class && _a0->inst_class->name &&
                                        (strstr(_a0->inst_class->name, "InetAddress") != NULL || strstr(_a0->inst_class->name, "Inet4Address") != NULL || strstr(_a0->inst_class->name, "Inet6Address") != NULL)) {
                                        _ao->native_handle = (intptr_t)_av.data;
                                        if (_a0->text)
                                            { _ao->text = vm_dup_str(_a0->text); _ao->text_owned = 1; }
                                    } else {
                                        const char *_hs = value_as_string(vm, &_av);
                                        if (_hs)
                                            { _ao->text = vm_dup_str(_hs); _ao->text_owned = 1; }
                                    }
                                }
                            }
                            if (!_ao->text) {
                                _ao->text = vm_dup_str("0.0.0.0");
                                _ao->text_owned = 1;
                            }
                        }
                    }
                    f->sp -= 1 + _slots;
                    break;
                }
                if (strcmp(owner, "org/springframework/boot/web/embedded/tomcat/TomcatWebServer") == 0 &&
                    strcmp(name, "getContextPath") == 0 &&
                    strcmp(desc, "()Ljava/lang/String;") == 0) {
                    f->sp--;
                    int es = heap_new_string(vm, "", 0);
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = es >= 0 ? v_ref(es) : v_null();
                    break;
                }
                if (strcmp(owner, "org/springframework/boot/SpringApplication") == 0 &&
                    strcmp(name, "deduceMainApplicationClass") == 0 &&
                    strcmp(desc, "()Ljava/lang/Class;") == 0) {
                    f->sp--; /* receiver */
                    int ch = vm_find_main_class_obj(vm);
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = ch < 0 ? v_null() : v_ref(ch);
                    break;
                }
                /* Object.<init>：Bootstrap 有真实空方法则走通用路径；否则丢弃 this（兼容） */
                if (strcmp(owner, "java/lang/Object") == 0 &&
                    strcmp(name, "<init>") == 0) {
                    LoadedClass *obj = (_mres && _mres->lc)
                        ? _mres->lc : cl_load(vm->loader, "java/lang/Object");
                    const MethodInfo *om =
                        obj ? cf_find_method(&obj->cf, "<init>", desc) : NULL;
                    if (!obj || !om || !om->code) {
                        if (f->sp < 1) return exec_fail_dbg(vm, __LINE__);
                        f->sp--;
                        break;
                    }
                }
                int _special_link_cached =
                    (_mres && _mres->state == 2 && _mres->kind == 1 &&
                     _mres->lc && _mres->decl && _mres->m);
                LoadedClass *lc = _special_link_cached
                    ? _mres->lc : cl_load(vm->loader, owner);
                if (!lc) return exec_fail_dbg(vm, __LINE__);
                ENSURE_INIT_OR_BREAK(vm, lc);
                const MethodInfo *callee = NULL;
                LoadedClass *decl = NULL;
                if (_special_link_cached) {
                    decl = _mres->decl;
                    callee = _mres->m;
                } else if (strcmp(name, "<init>") == 0) {
                    /* 构造器不继承（JLS 8.8）：只在点名的类里找，绝不沿父链上溯，
                       否则 B 的 super() 可能错误地命中 A 的父类构造器 */
                    const MethodInfo *m = cf_find_method(&lc->cf, name, desc);
                    if (m && m->code) {
                        decl = lc;
                        callee = m;
                    }
                } else {
                    /* super.m() 与 private 方法：静态绑定到点名的类（含父链） */
                    decl = method_owner_cached(vm, lc, name, desc, &callee);
                }
                if (!decl || !callee) {
                    fprintf(stderr, "csgv: unknown special method %s.%s\n", owner, name);
                    return exec_fail_dbg(vm, __LINE__);
                }
                if (_mres && _mres->state == 2 && _mres->kind == 1) {
                    _mres->lc = lc;
                    _mres->decl = decl;
                    _mres->m = callee;
                }
                int argc = desc_arg_slots(desc);
                if (f->sp < argc + 1) return exec_fail_dbg(vm, __LINE__);
                if (_mres && _mres->state == 0) {
                    _mres->kind = 1;
                    _mres->argc = argc;
                    _mres->is_static = 0;
                    _mres->name = name;
                    _mres->desc = desc;
                    _mres->owner = owner;
                    _mres->lc = lc;
                    _mres->decl = decl;
                    _mres->m = callee;
                    if (!special_special_call(owner, name)) {
                        _mres->state = 1;
                    } else {
                        _mres->state = 2;
                    }
                }
                Value special_recv = f->stack[f->sp - 1 - argc];
                if (special_recv.kind == VAL_NULL) {
                    if (throw_null_pointer(vm, at) != 0) return exec_fail_dbg(vm, __LINE__);
                    break;
                }
                if (callee->access_flags & ACC_NATIVE) {
                    if (native_invoke(vm, f, decl, callee, argc, 1, at) != 0) return exec_fail_dbg(vm, __LINE__);
                    break;
                }
                if (!callee->code) {
                    fprintf(stderr, "csgv: unknown special method %s.%s\n", owner, name);
                    return exec_fail_dbg(vm, __LINE__);
                }
                ENSURE_INIT_OR_BREAK(vm, decl);
                if (vm->frame_count >= FRAME_CAP) {
                    fprintf(stderr, "csgv: call stack overflow\n");
                    return exec_fail_dbg(vm, __LINE__);
                }
                Frame nf;
                if (frame_begin_call(vm, &nf, callee, decl, f, argc, 1, at) != 0) return exec_fail_dbg(vm, __LINE__);
                if (frame_enter_sync(vm, &nf) != 0) {
                    frame_release(&nf);
                    return exec_fail_dbg(vm, __LINE__);
                }
                vm->frames[vm->frame_count++] = nf;
                break;
    } while (0);
    return 0;
}

/* invokestatic 的 fast_tag=8 子操作（pad0）：结果与本文件慢路径中对应分支一致 */
enum { SFB_NONE = 0, SFB_THREAD_CURRENT, SFB_SYSTEM };

static uint8_t static_builtin_classify(const char *owner, const char *name, const char *desc) {
    if (owner[0] != 'j' || strncmp(owner, "java/lang/", 10) != 0) return SFB_NONE;
    if (strcmp(owner + 10, "Thread") == 0) {
        if (strcmp(name, "currentThread") == 0 && strcmp(desc, "()Ljava/lang/Thread;") == 0)
            return SFB_THREAD_CURRENT;
        return SFB_NONE;
    }
    if (strcmp(owner + 10, "System") == 0) {
        if (strcmp(name, "getProperties") != 0 && strcmp(name, "getenv") != 0 &&
            strcmp(name, "currentThread") != 0)
            return SFB_SYSTEM;
    }
    return SFB_NONE;
}

/* 调用方已把 pc 前移到下一条指令；返回 0=成功 非 0=失败 */
int static_fast_builtin(Vm *vm, Frame *f, CpMethodRes *mr, uint32_t at) {
    if (mr->pad0 == SFB_THREAD_CURRENT) {
#if defined(_WIN32) || defined(__CYGWIN__)
        int th = csgv_current_thread_obj(vm);
#else
        int th = fake_main_thread_handle(vm);
#endif
        if (th < 0 || f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_ref(th);
        return 0;
    }
    return system_static_invoke(vm, f, mr->name, mr->desc, mr->argc, at, &mr->pad1);
}

int vm_invokestatic_slow(Vm *vm, Frame *f, uint16_t idx, CpMethodRes *_mres, uint32_t at) {
    do {
                f->pc += 2;
                const char *desc = NULL;
                const char *name = ref_full(f->clazz, idx, &desc);
                const char *owner = cf_ref_class_name(f->clazz, idx);
                if (!name || !desc || !owner) {
                    fprintf(stderr, "csgv: bad invokestatic constant\n");
                    return exec_fail_dbg(vm, __LINE__);
                }
                /* 已确认走通用静态链接的 state=2 站点：跳过整条 owner/name 特判链
                   （sv_tag=0xFFFE 为记忆哨兵，lc/decl/m 存缓存结果）。 */
                if (!vm->trace && _mres && _mres->state == 2 && _mres->kind == 2 &&
                    _mres->fast_tag == 0 && _mres->lc && _mres->decl && _mres->m &&
                    _mres->sv_tag == 0xFFFE)
                    goto static_generic_resolve;
                if (_mres && _mres->fast_tag == 0 && _mres->state == 0) {
                    uint8_t _sfb = static_builtin_classify(owner, name, desc);
                    if (_sfb != SFB_NONE) {
                        _mres->argc = desc_arg_slots(desc);
                        _mres->name = name;
                        _mres->desc = desc;
                        _mres->owner = owner;
                        _mres->pad0 = _sfb;
                        _mres->fast_tag = 8;
                    }
                }
                /* java/lang/System 静态调用早分派：本函数在 system_static_invoke 之前只对
                   getProperties / getenv / currentThread 做了特判，其余直接交给它，结果等价。 */
                if (owner[0] == 'j' && strcmp(owner, "java/lang/System") == 0 &&
                    strcmp(name, "getProperties") != 0 && strcmp(name, "getenv") != 0 &&
                    strcmp(name, "currentThread") != 0) {
                    int _sr = system_static_invoke(vm, f, name, desc, desc_arg_slots(desc), at, _mres ? &_mres->pad1 : NULL);
                    if (_sr != 0) return exec_fail_dbg(vm, __LINE__);
                    break;
                }
                if (getenv("CSG_DEBUG_TOMCAT") && (strstr(owner, "org/apache/catalina") || strstr(owner, "org/springframework/boot/tomcat"))) {
                    fprintf(stderr, "[tomcat-s] %s.%s%s\n", owner, name, desc);
                    fflush(stderr);
                }
                {
                    int _ii = inet_invoke_try(vm, f, owner, name, desc, desc_arg_slots(desc), 0);
                    if (_ii < 0) return exec_fail_dbg(vm, __LINE__);
                    if (_ii > 0) {
                        if (_mres && _mres->state == 1) _mres->state = 2;
                        break;
                    }
                }
                if (strcmp(owner, "java/util/concurrent/atomic/AtomicReferenceFieldUpdater") == 0 ||
                    strcmp(owner, "java/util/concurrent/atomic/AtomicIntegerFieldUpdater") == 0 ||
                    strcmp(owner, "java/util/concurrent/atomic/AtomicLongFieldUpdater") == 0) {
                    int fac = desc_arg_slots(desc);
                    if (strcmp(name, "newUpdater") == 0 && fac >= 2 && f->sp >= fac) {
                        Value tv = f->stack[f->sp - fac];
                        Value fv = f->stack[f->sp - 1];
                        const char *cls = NULL;
                        if (tv.kind == VAL_REF) {
                            Obj *to = heap_get(vm, tv.data);
                            if (to && to->kind == OBJ_CLASS) cls = to->text;
                        }
                        const char *field = (fv.kind == VAL_REF) ? value_as_string(vm, &fv) : NULL;
                        int vh = alloc_var_handle(vm, cls ? cls : "", field ? field : "", 0);
                        if (vh < 0) return exec_fail_dbg(vm, __LINE__);
                        f->sp -= fac;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_ref(vh);
                        break;
                    }
                }
                if (strcmp(owner, "java/net/NetworkInterface") == 0) {
                    int fac = desc_arg_slots(desc);
                    if (f->sp < fac) return exec_fail_dbg(vm, __LINE__);
                    if (strcmp(name, "getNetworkInterfaces") == 0) {
                        f->sp -= fac;
                        int eh = heap_alloc(vm, OBJ_EMPTY_ENUMERATION);
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = (eh >= 0) ? v_ref(eh) : v_null();
                        break;
                    }
                    if (strcmp(name, "getByInetAddress") == 0 || strcmp(name, "getByName") == 0) {
                        f->sp -= fac;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_null();
                        break;
                    }
                }
                if (strcmp(owner, "java/nio/file/Files") == 0) {
                    int fac = desc_arg_slots(desc);
                    if (f->sp < fac) return exec_fail_dbg(vm, __LINE__);
                    Value p0 = f->stack[f->sp - fac];
                    if (strcmp(name, "createTempDirectory") == 0) {
                        const char *pfx = value_path_text(vm, &p0);
                        f->sp -= fac;
                        char tmpdir[1024];
                        csgv_tomcat_temp_path(tmpdir, sizeof(tmpdir), (pfx && pfx[0]) ? pfx : "tomcat");
                        int ph = make_path_obj(vm, tmpdir);
                        if (ph < 0) return exec_fail_dbg(vm, __LINE__);
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_ref(ph);
                        break;
                    }
                    if (strcmp(name, "createDirectory") == 0 || strcmp(name, "createDirectories") == 0) {
                        const char *dir = value_path_text(vm, &p0);
                        if (dir && dir[0]) CreateDirectoryA(dir, NULL);
                        f->sp -= fac;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = p0;
                        break;
                    }
                    if (strcmp(name, "exists") == 0) {
                        const char *pth = value_path_text(vm, &p0);
                        int ex = (pth && pth[0] && GetFileAttributesA(pth) != INVALID_FILE_ATTRIBUTES) ? 1 : 0;
                        f->sp -= fac;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_int(ex);
                        break;
                    }
                    if (strcmp(name, "delete") == 0 || strcmp(name, "deleteIfExists") == 0) {
                        const char *pth = value_path_text(vm, &p0);
                        int ok = 0;
                        if (pth && pth[0]) {
                            DWORD at = GetFileAttributesA(pth);
                            if (at != INVALID_FILE_ATTRIBUTES) {
                                if (at & FILE_ATTRIBUTE_DIRECTORY) ok = RemoveDirectoryA(pth) ? 1 : 0;
                                else ok = DeleteFileA(pth) ? 1 : 0;
                            }
                        }
                        f->sp -= fac;
                        if (strcmp(name, "delete") == 0 && !ok) {
                            if (throw_exception_at(vm, vm_alloc_exception(vm, "java/nio/file/NoSuchFileException"), at) != 0) return exec_fail_dbg(vm, __LINE__);
                            break;
                        }
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_int(strcmp(name, "deleteIfExists") == 0 ? ok : 0);
                        if (strcmp(name, "delete") == 0) f->sp--;
                        break;
                    }
                    if (strcmp(name, "notExists") == 0) {
                        const char *pth = value_path_text(vm, &p0);
                        int ex = (pth && pth[0] && GetFileAttributesA(pth) != INVALID_FILE_ATTRIBUTES) ? 1 : 0;
                        f->sp -= fac;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_int(ex ? 0 : 1);
                        break;
                    }
                    if (strcmp(name, "isDirectory") == 0 || strcmp(name, "isRegularFile") == 0 ||
                        strcmp(name, "isReadable") == 0 || strcmp(name, "isWritable") == 0 ||
                        strcmp(name, "isExecutable") == 0 || strcmp(name, "isHidden") == 0 ||
                        strcmp(name, "isSymbolicLink") == 0) {
                        const char *pth = value_path_text(vm, &p0);
                        int r = 0;
                        if (pth && pth[0]) {
                            DWORD at = GetFileAttributesA(pth);
                            if (at != INVALID_FILE_ATTRIBUTES) {
                                if (strcmp(name, "isDirectory") == 0) r = (at & FILE_ATTRIBUTE_DIRECTORY) ? 1 : 0;
                                else if (strcmp(name, "isRegularFile") == 0) r = (at & FILE_ATTRIBUTE_DIRECTORY) ? 0 : 1;
                                else if (strcmp(name, "isReadable") == 0) r = 1;
                                else if (strcmp(name, "isWritable") == 0 || strcmp(name, "isExecutable") == 0) {
                                    HANDLE wh = CreateFileA(pth, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                                            NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
                                    if (wh != INVALID_HANDLE_VALUE) { CloseHandle(wh); r = 1; }
                                } else r = 0; /* isHidden/isSymbolicLink 未做完整判定，按 false */
                            }
                        }
                        f->sp -= fac;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_int(r);
                        break;
                    }
                    if (strcmp(name, "size") == 0) {
                        const char *pth = value_path_text(vm, &p0);
                        long sz = 0; int ok = 0;
                        if (pth && pth[0]) {
                            WIN32_FILE_ATTRIBUTE_DATA fad;
                            if (GetFileAttributesExA(pth, GetFileExInfoStandard, &fad) &&
                                !(fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
                                sz = (long)(((uint64_t)fad.nFileSizeHigh << 32) | (uint64_t)fad.nFileSizeLow);
                                ok = 1;
                            }
                        }
                        f->sp -= fac;
                        if (!ok) {
                            if (throw_exception_at(vm, vm_alloc_exception(vm, "java/nio/file/NoSuchFileException"), at) != 0) return exec_fail_dbg(vm, __LINE__);
                            break;
                        }
                        if (push_long(f, (int64_t)sz) != 0) return exec_fail_dbg(vm, __LINE__);
                        break;
                    }
                    if (strcmp(name, "newDirectoryStream") == 0) {
                        /* 重载：(Path) / (Path,String glob) / (Path,Filter)；Filter 重载不单独支持，按全部条目处理 */
                        Value globv; memset(&globv, 0, sizeof(globv));
                        if (fac >= 2) globv = f->stack[f->sp - fac + 1];
                        const char *dir = value_path_text(vm, &p0);
                        char dirbuf[1024];
                        snprintf(dirbuf, sizeof(dirbuf), "%s", dir ? dir : "");
                        const char *glob = NULL;
                        if (globv.kind == VAL_REF) {
                            Obj *go = heap_get(vm, globv.data);
                            if (go && string_is_object(go)) glob = value_as_string(vm, &globv);
                        }
                        f->sp -= fac;
                        int dsh = -1;
                        if (dirbuf[0] == 0 || make_dir_stream(vm, dirbuf, glob, &dsh) != 0) {
                            if (throw_exception_at(vm, vm_alloc_exception(vm, "java/nio/file/NoSuchFileException"), at) != 0) return exec_fail_dbg(vm, __LINE__);
                            break;
                        }
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_ref(dsh);
                        break;
                    }
                    if (strcmp(name, "newInputStream") == 0 || strcmp(name, "readAllBytes") == 0) {
                        const char *pth = value_path_text(vm, &p0);
                        char fbuf[1024];
                        snprintf(fbuf, sizeof(fbuf), "%s", pth ? pth : "");
                        f->sp -= fac;
                        uint8_t *data = NULL; size_t got = 0;
                        int ok = 0;
                        if (fbuf[0]) {
                            FILE *fp = fopen(fbuf, "rb");
                            if (fp) {
                                fseek(fp, 0, SEEK_END); long fsz = ftell(fp); fseek(fp, 0, SEEK_SET);
                                if (fsz < 0) fsz = 0;
                                data = (uint8_t *)malloc((size_t)fsz + 1);
                                if (data) { got = (fsz > 0) ? fread(data, 1, (size_t)fsz, fp) : 0; ok = 1; }
                                fclose(fp);
                            }
                        }
                        if (!ok) {
                            free(data);
                            if (throw_exception_at(vm, vm_alloc_exception(vm, "java/nio/file/NoSuchFileException"), at) != 0) return exec_fail_dbg(vm, __LINE__);
                            break;
                        }
                        int rh = -1;
                        if (strcmp(name, "newInputStream") == 0) {
                            rh = make_byte_array_input_stream(vm, data, got);
                        } else {
                            rh = heap_alloc(vm, OBJ_BYTE_ARRAY);
                            if (rh >= 0) {
                                Obj *bo = heap_at(vm, rh);
                                bo->length = (int32_t)got;
                                bo->ints = (int32_t *)malloc((size_t)(got > 0 ? got : 1) * sizeof(int32_t));
                                if (!bo->ints) rh = -1;
                                else for (size_t bi = 0; bi < got; bi++) bo->ints[bi] = data[bi];
                            }
                        }
                        free(data);
                        if (rh < 0) return exec_fail_dbg(vm, __LINE__);
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_ref(rh);
                        break;
                    }
                }
                if ((strcmp(owner, "java/lang/StringUTF16") == 0 ||
                     strcmp(owner, "java/lang/StringLatin1") == 0 ||
                     strcmp(owner, "java/lang/StringCoding") == 0 ||
                     strcmp(owner, "java/util/concurrent/ConcurrentHashMap") == 0) &&
                    f->sp >= desc_arg_slots(desc)) {
                    LoadedClass *_slc = (_mres && _mres->lc)
                        ? _mres->lc : cl_load(vm->loader, owner);
                    if (_slc) {
                        int _sir = ensure_initialized(vm, _slc);
                        if (_sir == 2) break;
                        if (_sir != 0) return exec_fail_dbg(vm, __LINE__);
                        int _sargc = desc_arg_slots(desc);
                        int _sbi = string_static_builtin(vm, f, owner, name,
                                                         desc, _sargc, _mres ? &_mres->sv_tag : NULL);
                        if (_sbi < 0) return exec_fail_dbg(vm, __LINE__);
                        if (_sbi > 0) {
                            if (_mres) {
                                _mres->argc = _sargc;
                                _mres->name = name;
                                _mres->desc = desc;
                                _mres->owner = owner;
                                _mres->lc = _slc;
                                _mres->decl = _slc;
                                _mres->fast_tag = 2;
                                if (_mres->state == 0) _mres->state = 2;
                            }
                            break;
                        }
                    }
                }
                if (strcmp(owner, "java/lang/ClassLoader") == 0 &&
                    (strcmp(name, "getSystemResource") == 0 ||
                     strcmp(name, "getSystemResources") == 0 ||
                     strcmp(name, "getSystemResourceAsStream") == 0)) {
                    int _srac = desc_arg_slots(desc);
                    if (f->sp < _srac) return exec_fail_dbg(vm, __LINE__);
                    Value argv = f->stack[f->sp - _srac];
                    const char *rname = (argv.kind == VAL_REF) ? value_as_string(vm, &argv) : NULL;
                    f->sp -= _srac;
                    int rh = -1;
                    if (rname && rname[0]) {
                        if (strcmp(name, "getSystemResources") == 0) {
                            if (make_url_enum(vm, rname, -1, &rh) != 0) return exec_fail_dbg(vm, __LINE__);
                        } else if (strcmp(name, "getSystemResource") == 0) {
                            int *roots = NULL, n = 0;
                            if (cp_find_resource_roots(vm->classpath, rname, &roots, &n) == 0 && n > 0)
                                rh = make_url_obj(vm, roots[0], rname);
                            free(roots);
                        } else {
                            uint8_t *data = NULL; size_t dlen = 0;
                            if (cp_read_resource(vm->classpath, rname, &data, &dlen) == 0 && data) {
                                rh = make_byte_array_input_stream(vm, data, dlen);
                                free(data);
                            }
                        }
                    } else if (strcmp(name, "getSystemResources") == 0) {
                        rh = heap_alloc(vm, OBJ_EMPTY_ENUMERATION);
                    }
                    if (getenv("CSG_DEBUG_RES"))
                        fprintf(stderr, "[sys-%s] name=%s -> %d\n", name, rname ? rname : "(null)", rh);
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = rh >= 0 ? v_ref(rh) : v_null();
                    break;
                }
                                if (strcmp(owner, "java/util/ResourceBundle") == 0 && strcmp(name, "getBundle") == 0 && desc[0] == '(') {
                    int _argc = desc_arg_slots(desc);
                    if (_argc >= 1 && f->sp >= _argc) {
                        Value _nv = f->stack[f->sp - _argc];
                        const char *_bn = (_nv.kind == VAL_REF) ? value_as_string(vm, &_nv) : NULL;
                        if (_bn && strstr(_bn, "LocalStrings")) {
                            int _bs = (int)strlen(_bn);
                            if (_bs > 0) { /* keep name check side-effect free */ }
                            f->sp -= _argc;
                            int _bh = alloc_fake_instance(vm, "java/util/ResourceBundle");
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = (_bh >= 0) ? v_ref(_bh) : v_null();
                            break;
                        }
                    }
                }
                if (strcmp(owner, "org/springframework/context/annotation/ConfigurationClassUtils") == 0 &&
                    strcmp(name, "checkConfigurationClassCandidate") == 0) {
                    Value ca[2]; int cn = 0;
                    if (pop_method_args(f, desc, ca, &cn) != 0 || cn < 2) return exec_fail_dbg(vm, __LINE__);
                    Value bdval = ca[0];
                    LoadedClass *cul = cl_load(vm->loader, "org/springframework/context/annotation/ConfigurationClassUtils");
                    const MethodInfo *ccm = cul ? cf_find_method(&cul->cf, "checkConfigurationClassCandidate",
                        "(Lorg/springframework/beans/factory/config/BeanDefinition;Lorg/springframework/core/type/classreading/MetadataReaderFactory;)Z") : NULL;
                    Value rr; memset(&rr, 0, sizeof(rr)); rr.kind = VAL_INT; rr.data = 0;
                    if (cul && ccm && invoke_method_sync(vm, cul, ccm, 0, ca, cn, &rr) != 0) {
                        fprintf(stderr, "[chkcfg] invoke failed\n");
                        return exec_fail_dbg(vm, __LINE__);
                    }
                    if (getenv("CSG_DEBUG_BEANS")) {
                        const char *bc = "?";
                        if (bdval.kind == VAL_REF) {
                            Obj *bdo = heap_get(vm, bdval.data);
                            if (bdo && bdo->kind == OBJ_INSTANCE) {
                                Value bcv = obj_field_value_any(vm, bdo, "beanClassName");
                                if (bcv.kind == VAL_REF) { const char *q = value_as_string(vm, &bcv); if (q) bc = q; }
                            }
                        }
                        fprintf(stderr, "[chkcfg] %s -> %d\n", bc, rr.kind == VAL_INT ? rr.data : -9);
                    }
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = (rr.kind == VAL_INT) ? v_int(rr.data) : v_int(0);
                    break;
                }
                if (strcmp(owner, "org/slf4j/LoggerFactory") == 0 &&
                    strcmp(name, "loadExplicitlySpecified") == 0) {
                    Value sa[4]; int sn = 0;
                    if (pop_method_args(f, desc, sa, &sn) == 0) {
                        int ph = -1;
                        if (make_instance_noarg(vm, "ch/qos/logback/classic/spi/LogbackServiceProvider", &ph) == 0) {
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ph);
                            break;
                        }
                    }
                    return exec_fail_dbg(vm, __LINE__);
                }
                if (strcmp(owner, "org/springframework/boot/WebApplicationType") == 0 &&
                    strcmp(name, "deduceFromClasspath") == 0) {
                    const char *wat = vm_sysprop("spring.main.web-application-type");
                    if (wat && wat[0] && (wat[0]|32)=='n' && (wat[1]|32)=='o' && (wat[2]|32)=='n' && (wat[3]|32)=='e' && wat[4]==0) {
                        Value ev; if (make_enum_constant_by_name(vm, "org/springframework/boot/WebApplicationType", "NONE", &ev) == 0) {
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = ev; break;
                        }
                    }
                }
                if (strcmp(owner, "org/springframework/core/io/support/SpringFactoriesLoader") == 0 &&
                    strcmp(name, "loadFactoriesResource") == 0) {
                    Value sa[4]; int sn = 0;
                    if (pop_method_args(f, desc, sa, &sn) != 0 || sn < 2) return exec_fail_dbg(vm, __LINE__);
                    const char *res = (sa[1].kind == VAL_REF) ? value_as_string(vm, &sa[1]) : NULL;
                    if (getenv("CSG_DEBUG_BEANS")) fprintf(stderr, "[factories] res=%s\n", res ? res : "?");
                    int fmh = -1;
                    if (make_factories_map(vm, res ? res : "META-INF/spring.factories", &fmh) != 0) return exec_fail_dbg(vm, __LINE__);
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_ref(fmh);
                    break;
                }
                if (strcmp(owner, "java/lang/Class") == 0 &&
                    strcmp(name, "forName") == 0 && desc[0] == '(') {
                    Value args[4]; int n = 0;
                    if (pop_method_args(f, desc, args, &n) != 0 || n < 1) return exec_fail_dbg(vm, __LINE__);
                    int name_idx = 0;
                    if (n >= 2 && (strncmp(desc, "(Ljava/lang/Module;", 18) == 0 || value_as_string(vm, &args[0]) == NULL)) name_idx = 1;
                    const char *sname = value_as_string(vm, &args[name_idx]);
                    int ch = -1;
                    int missing = 0;
                    if (sname && sname[0]) {
                        char slash[512];
                        size_t k = 0;
                        for (size_t i = 0; sname[i] && k + 1 < sizeof(slash); i++)
                            slash[k++] = sname[i] == '.' ? '/' : sname[i];
                        slash[k] = 0;
                        int want_init = 1;
                        int init_arg = name_idx + 1;
                        if (init_arg < n && args[init_arg].kind == VAL_INT)
                            want_init = args[init_arg].data != 0;
                        if (slash[0] == '[' || primitive_class_binary_name(slash)) {
                            /* JDK Class.forName 支持数组名和 boolean/int/... 原始类型；
                               它们没有独立 LoadedClass，也不能抛 ClassNotFoundException。 */
                            ch = intern_class_obj(vm, slash);
                        } else {
                            LoadedClass *lc = cl_load(vm->loader, slash);
                            if (lc) {
                                ch = intern_class_obj(vm, slash);
                                if (want_init && ch >= 0) {
                                    int _eir = ensure_initialized(vm, lc);
                                    if (_eir != 0) { if (_eir == 2) break; return exec_fail_dbg(vm, __LINE__); }
                                }
                            } else missing = 1;
                        }
                    } else missing = 1;
                    if (missing) {
                        if (throw_exception_at(vm, vm_alloc_exception(vm, "java/lang/ClassNotFoundException"), at) != 0)
                            return exec_fail_dbg(vm, __LINE__);
                        break;
                    }
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = ch >= 0 ? v_ref(ch) : v_null();
                    break;
                }
                if (strcmp(owner, "java/lang/reflect/Proxy") == 0 &&
                    strcmp(name, "getInvocationHandler") == 0 && desc[0] == '(') {
                    Value pa[2]; int pn = 0;
                    if (pop_method_args(f, desc, pa, &pn) != 0) return exec_fail_dbg(vm, __LINE__);
                    Obj *po = (pn >= 1 && pa[0].kind == VAL_REF) ? heap_get(vm, pa[0].data) : NULL;
                    int hh = (po && po->kind == OBJ_PROXY) ? po->native_fd : -1;
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = (hh >= 0 && heap_get(vm, hh)) ? v_ref(hh) : v_null();
                    break;
                }
                if (strcmp(owner, "java/lang/reflect/Proxy") == 0 &&
                    strcmp(name, "isProxyClass") == 0 && desc[0] == '(') {
                    Value pa[2]; int pn = 0;
                    if (pop_method_args(f, desc, pa, &pn) != 0) return exec_fail_dbg(vm, __LINE__);
                    int yes = 0;
                    if (pn >= 1 && pa[0].kind == VAL_REF) {
                        Obj *co = heap_get(vm, pa[0].data);
                        if (co && co->kind == OBJ_CLASS && co->text &&
                            strncmp(co->text, "jdk/proxy", 9) == 0) yes = 1;
                    }
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_int(yes);
                    break;
                }
                if (strcmp(owner, "java/lang/reflect/Proxy") == 0 &&
                    strcmp(name, "newProxyInstance") == 0 && desc[0] == '(') {
                    Value pa[4]; int pn = 0;
                    if (pop_method_args(f, desc, pa, &pn) != 0 || pn < 3) return exec_fail_dbg(vm, __LINE__);
                    int syh = -1;
                    int syr = make_synthesized_annotation(vm, pa[2], &syh);
                    if (syr < 0) return exec_fail_dbg(vm, __LINE__);
                    if (syr == 0) {
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_ref(syh);
                        break;
                    }
                    /* 通用动态代理：保存接口列表与 InvocationHandler，调用时走 handler.invoke。 */
                    int ph = heap_alloc(vm, OBJ_PROXY);
                    if (ph < 0) return exec_fail_dbg(vm, __LINE__);
                    Obj *po = heap_at(vm, ph);
                    po->native_fd = (pa[2].kind == VAL_REF) ? pa[2].data : -1;
                    po->text = vm_dup_str("jdk/proxy1/$Proxy");
                    Obj *ia = (pa[1].kind == VAL_REF) ? heap_get(vm, pa[1].data) : NULL;
                    int in = (ia && ia->refs) ? ia->length : 0;
                    if (in < 0) in = 0;
                    if (in > 64) in = 64;
                    po->length = in;
                    po->refs = malloc((size_t)(in > 0 ? in : 1) * sizeof(int32_t));
                    if (!po->refs) return exec_fail_dbg(vm, __LINE__);
                    for (int i = 0; i < in; i++) po->refs[i] = ia->refs[i];
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_ref(ph);
                    break;
                }
                if (strcmp(owner, "java/util/ServiceLoader") == 0 &&
                    (strcmp(name, "load") == 0 || strcmp(name, "loadInstalled") == 0)) {
                    int slots = desc_arg_slots(desc);
                    if (f->sp < slots) return exec_fail_dbg(vm, __LINE__);
                    Value sarg0 = slots >= 1 ? f->stack[f->sp - slots] : v_null();
                    f->sp -= slots;
                    int eh = -1;
                    Obj *ifc = sarg0.kind == VAL_REF ? heap_get(vm, sarg0.data) : NULL;
                    if (ifc && ifc->kind == OBJ_CLASS && ifc->text && ifc->text[0]) {
                        if (make_service_loader(vm, ifc->text, &eh) != 0) return exec_fail_dbg(vm, __LINE__);
                        Obj *slo = (eh >= 0) ? heap_get(vm, eh) : NULL;
                        if (!slo || slo->kind != OBJ_SERVICE_LOADER || slo->length == 0) {
                            eh = heap_alloc(vm, OBJ_EMPTY_ITERABLE);
                            if (eh < 0) return exec_fail_dbg(vm, __LINE__);
                        }
                    } else {
                        eh = heap_alloc(vm, OBJ_EMPTY_ITERABLE);
                        if (eh < 0) return exec_fail_dbg(vm, __LINE__);
                    }
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_ref(eh);
                    break;
                }
                if (strcmp(owner, "java/lang/reflect/Array") == 0 &&
                    (strcmp(name, "newInstance") == 0 || strcmp(name, "newArray") == 0) && desc[0] == '(') {
                    Value args[4]; int n = 0;
                    if (pop_method_args(f, desc, args, &n) != 0 || n < 2) return exec_fail_dbg(vm, __LINE__);
                    if (args[1].kind == VAL_INT) {
                        Obj *co = (args[0].kind == VAL_REF) ? heap_get(vm, args[0].data) : NULL;
                        const char *cls = (co && co->kind == OBJ_CLASS) ? co->text : NULL;
                        if (getenv("CSG_DEBUG_DISP") && cls && strcmp(cls, "java/lang/Object") == 0 && args[1].data == 1) {
                            fprintf(stderr, "[arr1] Array.newInstance(Object,1) caller:");
                            for (int _fi = vm->frame_count - 1; _fi >= 0 && _fi >= vm->frame_count - 3; _fi--) {
                                Frame *_df = &vm->frames[_fi];
                                fprintf(stderr, " %s.%s", (_df->owner && _df->owner->name) ? _df->owner->name : "?",
                                        (_df->method && _df->clazz) ? cf_utf8(_df->clazz, _df->method->name_index) : "?");
                            }
                            fprintf(stderr, "\n");
                            fflush(stderr);
                        }
                        int ah = reflect_new_array(vm, cls, (int32_t)args[1].data);
                        if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_ref(ah);
                        break;
                    }
                    if (args[1].kind == VAL_REF) {
                        Obj *co = (args[0].kind == VAL_REF) ? heap_get(vm, args[0].data) : NULL;
                        Obj *dims_obj = (args[1].kind == VAL_REF) ? heap_get(vm, args[1].data) : NULL;
                        const char *cls = (co && co->kind == OBJ_CLASS) ? co->text : NULL;
                        int ndims = dims_obj ? dims_obj->length : 0;
                        if (!cls || !dims_obj || dims_obj->kind != OBJ_INT_ARRAY ||
                            !dims_obj->ints || ndims < 1 || ndims > 255) {
                            return exec_fail_dbg(vm, __LINE__);
                        }
                        int32_t dims[256];
                        for (int i = 0; i < ndims; i++) {
                            dims[i] = dims_obj->ints[i];
                            if (dims[i] < 0) return exec_fail_dbg(vm, __LINE__);
                        }
                        int ah = reflect_new_multi_array(vm, cls, dims, ndims);
                        if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_ref(ah);
                        break;
                    }
                }
                if (strcmp(owner, "java/lang/reflect/Array") == 0 &&
                    (strcmp(name, "getLength") == 0 || strcmp(name, "get") == 0 || strcmp(name, "set") == 0) &&
                    desc[0] == '(') {
                    Value aa[4]; int an = 0;
                    if (pop_method_args(f, desc, aa, &an) != 0) return exec_fail_dbg(vm, __LINE__);
                    if (strcmp(name, "getLength") == 0 && an >= 1) {
                        Obj *ao = aa[0].kind == VAL_REF ? heap_get(vm, aa[0].data) : NULL;
                        int len = (ao && ao->kind != OBJ_INSTANCE) ? ao->length : 0;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_int(len);
                        break;
                    }
                    if (strcmp(name, "get") == 0 && an >= 2) {
                        Obj *ao = aa[0].kind == VAL_REF ? heap_get(vm, aa[0].data) : NULL;
                        int32_t ix = 0; value_as_int(&aa[1], &ix);
                        Value rv = v_null();
                        if (ao && ix >= 0 && ix < ao->length) {
                            if (obj_is_ref_array(ao->kind) && ao->refs) {
                                int h = ao->refs[ix]; rv = h >= 0 ? v_ref(h) : v_null();
                            } else if (ao->kind == OBJ_INT_ARRAY || ao->kind == OBJ_BYTE_ARRAY || ao->kind == OBJ_SHORT_ARRAY) {
                                int h = box_primitive_value(vm, ao->kind == OBJ_BYTE_ARRAY ? 'B' : (ao->kind == OBJ_SHORT_ARRAY ? 'S' : 'I'), ao->ints ? ao->ints[ix] : 0, 0);
                                rv = h >= 0 ? v_ref(h) : v_null();
                            } else if (ao->kind == OBJ_LONG_ARRAY) {
                                int h = box_primitive_value(vm, 'J', ao->longs ? ao->longs[ix] : 0, 0);
                                rv = h >= 0 ? v_ref(h) : v_null();
                            } else if (ao->kind == OBJ_DOUBLE_ARRAY) {
                                int h = box_primitive_value(vm, 'D', 0, ao->doubles ? ao->doubles[ix] : 0);
                                rv = h >= 0 ? v_ref(h) : v_null();
                            } else if (ao->kind == OBJ_FLOAT_ARRAY) {
                                int h = box_primitive_value(vm, 'F', 0, ao->floats ? ao->floats[ix] : 0);
                                rv = h >= 0 ? v_ref(h) : v_null();
                            } else if (ao->kind == OBJ_CHAR_ARRAY) {
                                int h = box_primitive_value(vm, 'C', ao->ints ? ao->ints[ix] : 0, 0);
                                rv = h >= 0 ? v_ref(h) : v_null();
                            }
                        }
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = rv;
                        break;
                    }
                    if (strcmp(name, "set") == 0 && an >= 3) {
                        Obj *ao = aa[0].kind == VAL_REF ? heap_get(vm, aa[0].data) : NULL;
                        int32_t ix = 0; value_as_int(&aa[1], &ix);
                        if (ao && ix >= 0 && ix < ao->length) {
                            if (obj_is_ref_array(ao->kind) && ao->refs) {
                                ao->refs[ix] = aa[2].kind == VAL_REF ? aa[2].data : -1;
                            } else if (ao->ints) {
                                Value uv; memset(&uv, 0, sizeof(uv));
                                Obj *wo = aa[2].kind == VAL_REF ? heap_get(vm, aa[2].data) : NULL;
                                if (wo && wo->kind == OBJ_INSTANCE) wrapper_field_to_value(vm, wo, 'I', &uv);
                                else if (aa[2].kind == VAL_INT) uv = aa[2];
                                ao->ints[ix] = uv.kind == VAL_INT ? uv.data : 0;
                            }
                        }
                        break;
                    }
                }
                if (strcmp(owner, "org/springframework/core/NativeDetector") == 0 &&
                    strcmp(name, "inNativeImage") == 0 && strcmp(desc, "()Z") == 0) {
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_int(0);
                    break;
                }
                if (strcmp(owner, "java/lang/module/ModuleFinder") == 0 &&
                    strcmp(name, "ofSystem") == 0) {
                    int mh = alloc_fake_instance(vm, "java/lang/module/ModuleFinder");
                    if (mh < 0) return exec_fail_dbg(vm, __LINE__);
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_ref(mh);
                    break;
                }
                if (strcmp(owner, "org/springframework/cloud/bootstrap/encrypt/TextEncryptorUtils") == 0 &&
                    strcmp(name, "isLegacyBootstrap") == 0) {
                    f->sp -= desc_arg_slots(desc);
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_int(1);
                    break;
                }
                if (strcmp(owner, "sun/security/action/GetPropertyAction") == 0) {
                    if (strcmp(name, "privilegedGetProperties") == 0) {
                        int ph = heap_alloc(vm, OBJ_SYS_PROPS);
                        if (ph < 0) return exec_fail_dbg(vm, __LINE__);
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_ref(ph);
                        break;
                    }
                    if (strcmp(name, "privilegedGetProperty") == 0) {
                        Value args[4]; int n = 0;
                        if (pop_method_args(f, desc, args, &n) != 0) return exec_fail_dbg(vm, __LINE__);
                        const char *key = (n >= 1) ? value_as_string(vm, &args[0]) : NULL;
                        const char *val = vm_sysprop(key);
                        if (val) {
                            int sh = string_alloc(vm, val, strlen(val));
                            if (sh < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(sh);
                        } else if (n >= 2) {
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = args[1];
                        } else {
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_null();
                        }
                        break;
                    }
                }
                if (strcmp(owner, "java/lang/System") == 0 &&
                    strcmp(name, "getProperties") == 0) {
                    int ph = heap_alloc(vm, OBJ_SYS_PROPS);
                    if (ph < 0) return exec_fail_dbg(vm, __LINE__);
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_ref(ph);
                    break;
                }
                if (strcmp(owner, "jdk/internal/misc/VM") == 0 &&
                    strcmp(name, "initLevel") == 0) {
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_int(4);
                    break;
                }
                if (strcmp(owner, "java/lang/ClassLoader") == 0 &&
                    (strcmp(name, "getPlatformClassLoader") == 0 || strcmp(name, "getBuiltinPlatformClassLoader") == 0)) {
                    int lh = vm_system_classloader_handle(vm);
                    if (lh < 0) return exec_fail_dbg(vm, __LINE__);
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_ref(lh);
                    break;
                }
                if (strcmp(owner, "java/lang/ClassLoader") == 0 &&
                    strcmp(name, "getSystemClassLoader") == 0) {
                    if (getenv("CSG_DEBUG_CL")) fprintf(stderr, "[getsyscl] hit\n");
                    int lh = vm_system_classloader_handle(vm);
                    if (getenv("CSG_DEBUG_CL")) fprintf(stderr, "[getsyscl] lh=%d\n", lh);
                    if (lh < 0) return exec_fail_dbg(vm, __LINE__);
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_ref(lh);
                    break;
                }
                if (strcmp(owner, "jdk/internal/access/SharedSecrets") == 0 &&
                    strcmp(name, "getJavaLangAccess") == 0) {
                    int jh = heap_alloc(vm, OBJ_JLA);
                    if (jh < 0) return exec_fail_dbg(vm, __LINE__);
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_ref(jh);
                    break;
                }
#if defined(_WIN32) || defined(__CYGWIN__)
                if (strcmp(owner, "java/util/concurrent/locks/LockSupport") == 0) {
                    int _is_park = strcmp(name, "park") == 0;
                    int _is_nanos = strcmp(name, "parkNanos") == 0;
                    int _is_until = strcmp(name, "parkUntil") == 0;
                    if (_is_park || _is_nanos || _is_until) {
                        /* 无限期 park 也最多等 20ms：规范允许虚假唤醒，调用方都会循环重检条件，
                         * 这样即使某次 unpark 未能映射到目标线程也不会永久挂起。 */
                        long long _wait_ms = 20;
                        if (_is_nanos || _is_until) {
                            long long _lv = f->stack[f->sp - 2].ldata;
                            if (_is_nanos) _wait_ms = (_lv + 999999) / 1000000;
                            else {
                                FILETIME _ft; GetSystemTimeAsFileTime(&_ft);
                                long long _now = (long long)((((unsigned long long)_ft.dwHighDateTime << 32) |
                                                              _ft.dwLowDateTime) / 10000ULL) - 11644473600000LL;
                                _wait_ms = _lv - _now;
                            }
                            if (_wait_ms > 20) _wait_ms = 20;
                        }
                        f->sp -= desc_arg_slots(desc);
                        if (_wait_ms <= 0) break;
                        CsgvThreadState *_pts = csgv_tls_get();
                        if (_pts && InterlockedExchange(&_pts->park_permit, 0)) break;
                        if (_pts && !_pts->park_event) _pts->park_event = CreateEventA(NULL, FALSE, FALSE, NULL);
                        int _tk = vm_block_begin(vm);
                        if (_pts && _pts->park_event) WaitForSingleObject(_pts->park_event, (DWORD)_wait_ms);
                        else Sleep(1);
                        vm_block_end(vm, _tk);
                        if (_pts) InterlockedExchange(&_pts->park_permit, 0);
                        break;
                    }
                    if (strcmp(name, "unpark") == 0) {
                        Value _tv = f->stack[f->sp - 1];
                        f->sp -= desc_arg_slots(desc);
                        if (_tv.kind == VAL_REF) {
                            CsgvThreadState *_uts = NULL;
                            if (_tv.data == g_fake_main_thread) {
                                for (CsgvThreadState *_t = g_threads; _t; _t = _t->next)
                                    if (_t->is_main) { _uts = _t; break; }
                            } else {
                                _uts = csgv_find_thread_state(_tv.data);
                            }
                            if (_uts) {
                                InterlockedExchange(&_uts->park_permit, 1);
                                if (!_uts->park_event) _uts->park_event = CreateEventA(NULL, FALSE, FALSE, NULL);
                                if (_uts->park_event) SetEvent(_uts->park_event);
                            }
                        }
                        break;
                    }
                }
                if (strcmp(owner, "java/lang/Thread") == 0 &&
                    strcmp(name, "sleep") == 0 && strcmp(desc, "(J)V") == 0) {
                    Value _lv = f->stack[f->sp - 2];
                    long _ms = _lv.ldata;
                    f->sp -= 2;
                    if (_ms > 0) {
                        if (_ms > 10000) _ms = 10000;
                        int _tk = vm_block_begin(vm);
                        Sleep((DWORD)_ms);
                        vm_block_end(vm, _tk);
                    }
                    break;
                }
                if (strcmp(owner, "java/lang/Thread") == 0 &&
                    strcmp(name, "yield") == 0) {
                    int _tk = vm_block_begin(vm);
                    Sleep(0);
                    vm_block_end(vm, _tk);
                    break;
                }
                if (strcmp(owner, "java/nio/channels/ServerSocketChannel") == 0 &&
                    strcmp(name, "open") == 0) {
                    int _ac = desc_arg_slots(desc);
                    if (_ac == 1) f->sp--;
                    int _h = nio_new_server_channel(vm);
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = (_h >= 0) ? v_ref(_h) : v_null();
                    break;
                }
                if (nio_real_enabled() && strcmp(owner, "java/nio/channels/SocketChannel") == 0 &&
                    strcmp(name, "open") == 0) {
                    int _ac = desc_arg_slots(desc);
                    if (_ac == 0 || _ac == 1) {
                        int _h = nio_new_client_socket_channel(vm);
                        if (_ac == 1) {
                            Value _av = f->stack[--f->sp];
                            if (strncmp(desc, "(Ljava/net/ProtocolFamily;)", 27) != 0) {
                                int _cr = nio_socket_connect(vm, _h, (_av.kind == VAL_REF) ? _av.data : -1, at);
                                if (_cr == 0) break;
                                if (_cr < 0) return exec_fail_dbg(vm, __LINE__);
                            }
                        }
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = (_h >= 0) ? v_ref(_h) : v_null();
                        break;
                    }
                }
                if (strcmp(owner, "java/nio/channels/Selector") == 0 &&
                    strcmp(name, "open") == 0) {
                    int _h = nio_new_selector(vm);
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = (_h >= 0) ? v_ref(_h) : v_null();
                    break;
                }
#endif
                /* owner 也可能是 Thread 的子类（如 Netty 的 FastThreadLocalThread.currentThread()）。 */
                if (strcmp(name, "currentThread") == 0 &&
                    strcmp(desc, "()Ljava/lang/Thread;") == 0 &&
                    (strcmp(owner, "java/lang/Thread") == 0 ||
                     (vm->loader && class_is_or_extends(vm, cl_load(vm->loader, owner), "java/lang/Thread")))) {
#if defined(_WIN32) || defined(__CYGWIN__)
                    int th = csgv_current_thread_obj(vm);
#else
                    int th = fake_main_thread_handle(vm);
#endif
                    if (th < 0) return exec_fail_dbg(vm, __LINE__);
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_ref(th);
                    break;
                }
                if (strcmp(owner, "jdk/internal/reflect/Reflection") == 0 &&
                    strcmp(name, "getCallerClass") == 0) {
                    int slots = desc_arg_slots(desc);
                    if (f->sp < slots) return exec_fail_dbg(vm, __LINE__);
                    f->sp -= slots;
                    LoadedClass *co = NULL;
                    if (vm->frame_count >= 2)
                        co = vm->frames[vm->frame_count - 2].owner;
                    int ch = co ? intern_class_obj(vm, co->name) : -1;
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = ch < 0 ? v_null() : v_ref(ch);
                    break;
                }
                if (strcmp(owner, "jdk/internal/misc/VM") == 0 &&
                    strcmp(name, "getSavedProperty") == 0) {
                    Value args[4]; int n = 0;
                    if (pop_method_args(f, desc, args, &n) != 0) return exec_fail_dbg(vm, __LINE__);
                    const char *key = (n >= 1) ? value_as_string(vm, &args[0]) : NULL;
                    const char *val = vm_sysprop(key);
                    if (val) {
                        int sh = string_alloc(vm, val, strlen(val));
                        if (sh < 0) return exec_fail_dbg(vm, __LINE__);
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_ref(sh);
                    } else {
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_null();
                    }
                    break;
                }
                if (strcmp(owner, "jdk/internal/misc/VM") == 0 &&
                    strcmp(name, "isBooted") == 0) {
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_int(1);
                    break;
                }
                if (strcmp(owner, "java/lang/System") == 0 &&
                    strcmp(name, "getenv") == 0 && strcmp(desc, "()Ljava/util/Map;") == 0) {
                    int eh = heap_alloc(vm, OBJ_ENV_MAP);
                    if (eh < 0) return exec_fail_dbg(vm, __LINE__);
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_ref(eh);
                    break;
                }
                if (strcmp(owner, "java/time/ZoneId") == 0 && strcmp(name, "systemDefault") == 0 && strcmp(desc, "()Ljava/time/ZoneId;") == 0) {
                    Value zv;
                    if (get_static_ref_field(vm, "java/time/ZoneOffset", "UTC", &zv) == 0) {
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = zv;
                        break;
                    }
                }
                /* JDK17 CLDR TimeZoneNameUtility.loadZoneStrings 会全量反序列化全球 630+ 时区历史规则，
                   在纯解释无 GC 模式下耗时数十秒并分配数 GB 临时对象；直接返回常用标准时区表。 */
                if (strcmp(owner, "sun/util/locale/provider/TimeZoneNameUtility") == 0 &&
                    strcmp(name, "loadZoneStrings") == 0 &&
                    strcmp(desc, "(Ljava/util/Locale;)[[Ljava/lang/String;") == 0) {
                    if (f->sp < 1) return exec_fail_dbg(vm, __LINE__);
                    f->sp--; /* Locale */
                    static const char *const tz_rows[][7] = {
                        {"UTC", "Coordinated Universal Time", "UTC", "Coordinated Universal Time", "UTC", "Coordinated Universal Time", "UTC"},
                        {"GMT", "Greenwich Mean Time", "GMT", "Greenwich Mean Time", "GMT", "Greenwich Mean Time", "GMT"},
                        {"Etc/UTC", "Coordinated Universal Time", "UTC", "Coordinated Universal Time", "UTC", "Coordinated Universal Time", "UTC"},
                        {"Etc/GMT", "Greenwich Mean Time", "GMT", "Greenwich Mean Time", "GMT", "Greenwich Mean Time", "GMT"},
                        {"Asia/Shanghai", "China Standard Time", "CST", "China Daylight Time", "CDT", "China Time", "CT"},
                        {"Asia/Chongqing", "China Standard Time", "CST", "China Daylight Time", "CDT", "China Time", "CT"},
                        {"Asia/Hong_Kong", "Hong Kong Standard Time", "HKT", "Hong Kong Summer Time", "HKST", "Hong Kong Time", "HKT"},
                        {"Asia/Taipei", "Taipei Standard Time", "CST", "Taipei Daylight Time", "CDT", "Taipei Time", "CT"},
                        {"Asia/Tokyo", "Japan Standard Time", "JST", "Japan Daylight Time", "JDT", "Japan Time", "JT"},
                        {"Asia/Seoul", "Korean Standard Time", "KST", "Korean Daylight Time", "KDT", "Korean Time", "KT"},
                        {"Asia/Singapore", "Singapore Standard Time", "SGT", "Singapore Standard Time", "SGT", "Singapore Time", "SGT"},
                        {"Europe/London", "Greenwich Mean Time", "GMT", "British Summer Time", "BST", "United Kingdom Time", "GMT"},
                        {"Europe/Paris", "Central European Standard Time", "CET", "Central European Summer Time", "CEST", "Central European Time", "CET"},
                        {"Europe/Berlin", "Central European Standard Time", "CET", "Central European Summer Time", "CEST", "Central European Time", "CET"},
                        {"America/New_York", "Eastern Standard Time", "EST", "Eastern Daylight Time", "EDT", "Eastern Time", "ET"},
                        {"America/Chicago", "Central Standard Time", "CST", "Central Daylight Time", "CDT", "Central Time", "CT"},
                        {"America/Los_Angeles", "Pacific Standard Time", "PST", "Pacific Daylight Time", "PDT", "Pacific Time", "PT"},
                        {"Australia/Sydney", "Australian Eastern Standard Time", "AEST", "Australian Eastern Daylight Time", "AEDT", "Eastern Australia Time", "AET"}
                    };
                    const int nrows = (int)(sizeof(tz_rows) / sizeof(tz_rows[0]));
                    int32_t dims[2] = { nrows, 7 };
                    int ah = reflect_new_multi_array(vm, "java/lang/String", dims, 2);
                    if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                    Obj *outer = heap_get(vm, ah);
                    for (int r = 0; r < nrows && outer && outer->refs; r++) {
                        Obj *row = heap_get(vm, outer->refs[r]);
                        if (!row || !row->refs) continue;
                        for (int c = 0; c < 7; c++) {
                            int sh = string_alloc(vm, tz_rows[r][c], strlen(tz_rows[r][c]));
                            if (sh < 0) return exec_fail_dbg(vm, __LINE__);
                            /* string_alloc 可能触发 heap_blocks 扩容但块内地址稳定，仍用句柄重新取值更安全 */
                            row = heap_get(vm, heap_get(vm, ah)->refs[r]);
                            row->refs[c] = sh;
                        }
                    }
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_ref(ah);
                    break;
                }
                if ((strcmp(owner, "org/apache/tomcat/util/res/StringManager") == 0 || strcmp(owner, "org/apache/naming/StringManager") == 0) && strcmp(name, "getManager") == 0) {
                    Value sa[4]; int sn = 0;
                    if (pop_method_args(f, desc, sa, &sn) != 0) return exec_fail_dbg(vm, __LINE__);
                    int smh = alloc_fake_instance(vm, owner);
                    if (smh < 0) return exec_fail_dbg(vm, __LINE__);
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_ref(smh);
                    break;
                }
                if (strcmp(owner, "org/apache/juli/logging/LogFactory") == 0 && strcmp(name, "getLog") == 0) {
                    Value sa[4]; int sn = 0;
                    if (pop_method_args(f, desc, sa, &sn) != 0) return exec_fail_dbg(vm, __LINE__);
                    int lh = alloc_fake_instance(vm, "org/apache/juli/logging/DirectJDKLog");
                    if (lh < 0) return exec_fail_dbg(vm, __LINE__);
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_ref(lh);
                    break;
                }
                if (strcmp(owner, "java/util/logging/Logger") == 0 && strcmp(name, "getLogger") == 0) {
                    Value sa[4]; int sn = 0;
                    if (pop_method_args(f, desc, sa, &sn) != 0) return exec_fail_dbg(vm, __LINE__);
                    int lh = alloc_fake_instance(vm, "java/util/logging/Logger");
                    if (lh < 0) return exec_fail_dbg(vm, __LINE__);
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_ref(lh);
                    break;
                }
                if (strcmp(owner, "java/lang/ModuleLayer") == 0 &&
                    strcmp(name, "boot") == 0 &&
                    strcmp(desc, "()Ljava/lang/ModuleLayer;") == 0) {
                    int mh = alloc_fake_instance(vm, "java/lang/ModuleLayer");
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = (mh >= 0) ? v_ref(mh) : v_null();
                    break;
                }
                if (strcmp(owner, "java/lang/management/ManagementFactory") == 0) {
                    if (strcmp(name, "getPlatformMXBeans") == 0 &&
                        strcmp(desc, "(Ljava/lang/Class;)Ljava/util/List;") == 0) {
                        if (f->sp < 1) return exec_fail_dbg(vm, __LINE__);
                        f->sp--; /* MXBean class */
                        int lh = -1;
                        if (make_string_arraylist(vm, NULL, 0, &lh) != 0 || lh < 0)
                            return exec_fail_dbg(vm, __LINE__);
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_ref(lh);
                        break;
                    }
                    if (strcmp(name, "getPlatformMXBean") == 0 &&
                        strcmp(desc, "(Ljava/lang/Class;)Ljava/lang/management/PlatformManagedObject;") == 0) {
                        if (f->sp < 1) return exec_fail_dbg(vm, __LINE__);
                        Value cv = f->stack[--f->sp];
                        Obj *co = cv.kind == VAL_REF ? heap_get(vm, cv.data) : NULL;
                        const char *cn = (co && co->kind == OBJ_CLASS && co->text) ? co->text :
                                         (co && co->inst_class && co->inst_class->name) ? co->inst_class->name : NULL;
                        int bh = cn ? alloc_fake_instance(vm, cn) : -1;
                        if (bh < 0) return exec_fail_dbg(vm, __LINE__);
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_ref(bh);
                        break;
                    }
                    if ((strcmp(name, "getMemoryPoolMXBeans") == 0 ||
                         strcmp(name, "getGarbageCollectorMXBeans") == 0 ||
                         strcmp(name, "getMemoryManagerMXBeans") == 0) &&
                        strcmp(desc, "()Ljava/util/List;") == 0) {
                        int lh = -1;
                        if (make_string_arraylist(vm, NULL, 0, &lh) != 0 || lh < 0)
                            return exec_fail_dbg(vm, __LINE__);
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_ref(lh);
                        break;
                    }
                    if ((strcmp(name, "getClassLoadingMXBean") == 0 &&
                         strcmp(desc, "()Ljava/lang/management/ClassLoadingMXBean;") == 0) ||
                        (strcmp(name, "getThreadMXBean") == 0 &&
                         strcmp(desc, "()Ljava/lang/management/ThreadMXBean;") == 0) ||
                        (strcmp(name, "getMemoryMXBean") == 0 &&
                         strcmp(desc, "()Ljava/lang/management/MemoryMXBean;") == 0) ||
                        (strcmp(name, "getCompilationMXBean") == 0 &&
                         strcmp(desc, "()Ljava/lang/management/CompilationMXBean;") == 0) ||
                        (strcmp(name, "getOperatingSystemMXBean") == 0 &&
                         strcmp(desc, "()Ljava/lang/management/OperatingSystemMXBean;") == 0)) {
                        const char *bean =
                            strcmp(name, "getClassLoadingMXBean") == 0 ? "java/lang/management/ClassLoadingMXBean" :
                            strcmp(name, "getThreadMXBean") == 0 ? "java/lang/management/ThreadMXBean" :
                            strcmp(name, "getMemoryMXBean") == 0 ? "java/lang/management/MemoryMXBean" :
                            strcmp(name, "getOperatingSystemMXBean") == 0 ? "java/lang/management/OperatingSystemMXBean" :
                            "java/lang/management/CompilationMXBean";
                        int bh = alloc_fake_instance(vm, bean);
                        if (bh < 0) return exec_fail_dbg(vm, __LINE__);
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_ref(bh);
                        break;
                    }
                    if (strcmp(name, "getRuntimeMXBean") == 0 &&
                        strcmp(desc, "()Ljava/lang/management/RuntimeMXBean;") == 0) {
                        int rh = alloc_fake_instance(vm, "java/lang/management/RuntimeMXBean");
                        if (rh < 0) return exec_fail_dbg(vm, __LINE__);
                        Obj *ro = heap_get(vm, rh);
                        if (ro) {
                            const char *cp0 = vm->classpath ? vm->classpath : "";
                            char *semi = strchr(cp0, ';');
                            size_t clen = semi ? (size_t)(semi - cp0) : strlen(cp0);
                            char *txt = (char *)malloc(clen + 1);
                            if (txt) { memcpy(txt, cp0, clen); txt[clen] = 0; ro->text = txt; ro->text_owned = 1; }
                        }
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_ref(rh);
                        break;
                    }
                }
                if (strcmp(owner, "java/lang/System") == 0) {
                    int _sr = system_static_invoke(vm, f, name, desc, desc_arg_slots(desc), at, _mres ? &_mres->pad1 : NULL);
                    if (_sr != 0) return exec_fail_dbg(vm, __LINE__);
                    break;
                }
                if (strcmp(owner, "java/lang/invoke/MethodHandles") == 0 &&
                    strcmp(name, "lookup") == 0 && strcmp(desc, "()Ljava/lang/invoke/MethodHandles$Lookup;") == 0) {
                    int lh = alloc_lookup_obj(vm, f->owner ? f->owner->name : NULL);
                    if (lh < 0) return exec_fail_dbg(vm, __LINE__);
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_ref(lh);
                    break;
                }
                if (strcmp(owner, "java/lang/invoke/MethodHandles") == 0 &&
                    strcmp(name, "privateLookupIn") == 0 &&
                    desc_arg_slots(desc) >= 2) {
                    Value lookup = f->stack[--f->sp];
                    Value target = f->stack[--f->sp];
                    Obj *co = heap_get(vm, target.data);
                    const char *cls = (co && co->kind == OBJ_CLASS) ? co->text : NULL;
                    int lh = alloc_lookup_obj(vm, cls);
                    if (lh < 0) return exec_fail_dbg(vm, __LINE__);
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_ref(lh);
                    (void)lookup;
                    break;
                }
                if (strcmp(owner, "java/lang/invoke/MethodHandles") == 0 &&
                    strcmp(name, "arrayElementVarHandle") == 0 && desc_arg_slots(desc) == 1) {
                    Value av = f->stack[--f->sp];
                    const char *atn = "array";
                    if (av.kind == VAL_REF) {
                        Obj *co = heap_get(vm, av.data);
                        if (co && co->kind == OBJ_CLASS && co->text) atn = co->text;
                    }
                    int vh = alloc_var_handle(vm, atn, "$array", 0);
                    if (vh < 0) return exec_fail_dbg(vm, __LINE__);
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_ref(vh);
                    break;
                }
                if (strcmp(owner, "java/lang/invoke/MethodHandles") == 0 &&
                    strcmp(name, "byteArrayViewVarHandle") == 0 && desc_arg_slots(desc) == 2) {
                    Value ordv = f->stack[--f->sp];
                    Value viewv = f->stack[--f->sp];
                    const char *atn = "[I";
                    if (viewv.kind == VAL_REF) {
                        Obj *co = heap_get(vm, viewv.data);
                        if (co && co->kind == OBJ_CLASS && co->text) atn = co->text;
                    }
                    int vh = alloc_var_handle(vm, atn, "$barray", 0);
                    if (vh < 0) return exec_fail_dbg(vm, __LINE__);
                    Obj *vho = heap_get(vm, vh);
                    if (vho) vho->native_aux = byte_order_is_big(vm, ordv) ? 1 : 0;
                    if (getenv("CSG_DEBUG_VH"))
                        fprintf(stderr, "[byteArrayViewVarHandle] view=%s big=%d\n", atn, (int)(vho ? vho->native_aux : -1));
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_ref(vh);
                    break;
                }
                if (strcmp(owner, "jdk/internal/loader/BootLoader") == 0 &&
                    strcmp(name, "loadLibrary") == 0 &&
                    strcmp(desc, "(Ljava/lang/String;)V") == 0) {
                    /* 本 VM 的 JDK 原生方法由 C 实现，无需真正 dlopen 系统库 */
                    if (f->sp >= 1) f->sp -= 1;
                    break;
                }
                if (strcmp(owner, "jdk/internal/misc/Unsafe") == 0 &&
                    strcmp(name, "getUnsafe") == 0 &&
                    strcmp(desc, "()Ljdk/internal/misc/Unsafe;") == 0) {
                    int uh = alloc_fake_instance(vm, "jdk/internal/misc/Unsafe");
                    if (uh < 0) return exec_fail_dbg(vm, __LINE__);
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_ref(uh);
                    break;
                }
static_generic_resolve:
                LoadedClass *lc;
                const MethodInfo *callee = NULL;
                LoadedClass *decl = NULL;
                int _static_cached = (_mres && _mres->state == 2 && _mres->kind == 2 &&
                    _mres->fast_tag == 0 && _mres->lc && _mres->decl && _mres->m &&
                    _mres->sv_tag == 0xFFFE);
                if (_static_cached) {
                    lc = _mres->lc;
                    decl = _mres->decl;
                    callee = _mres->m;
                } else {
                    lc = cl_load(vm->loader, owner);
                    if (!lc) return exec_fail_dbg(vm, __LINE__);
                    ENSURE_INIT_OR_BREAK(vm, lc);
                    decl = method_owner_cached(vm, lc, name, desc, &callee);
                    if (!decl || !callee) {
                        fprintf(stderr, "csgv: unknown static method %s.%s\n",
                                owner, name);
                        return exec_fail_dbg(vm, __LINE__);
                    }
                    ENSURE_INIT_OR_BREAK(vm, decl);
                }
                int argc = desc_arg_slots(desc);
                if (_mres && _mres->state == 0) {
                    if (!static_special_call(owner, name) && (callee->access_flags & ACC_STATIC)) {
                        _mres->kind = 2;
                        _mres->argc = argc;
                        _mres->is_static = 1;
                        _mres->name = name;
                        _mres->desc = desc;
                        _mres->owner = owner;
                        _mres->lc = lc;
                        _mres->decl = decl;
                        _mres->m = callee;
                        _mres->state = 1;
                    } else {
                        _mres->kind = 2;
                        _mres->state = 2;
                    }
                }
                if (_mres && _mres->state == 2 && _mres->kind == 2 &&
                    _mres->fast_tag == 0 && !_static_cached) {
                    _mres->lc = lc;
                    _mres->decl = decl;
                    _mres->m = callee;
                    _mres->sv_tag = 0xFFFE;
                }
                /* 静态 native（S2 没有使用，但路径先走通，错误信息才准确） */
                if (callee->access_flags & ACC_NATIVE) {
                    if (native_invoke(vm, f, decl, callee, argc, 0, at) != 0) return exec_fail_dbg(vm, __LINE__);
                    break;
                }
                if (!callee->code) {
                    fprintf(stderr, "csgv: unknown static method %s.%s\n",
                            owner, name);
                    return exec_fail_dbg(vm, __LINE__);
                }
                if (vm->frame_count >= FRAME_CAP) {
                    fprintf(stderr, "csgv: call stack overflow\n");
                    return exec_fail_dbg(vm, __LINE__);
                }
                Frame nf;
                if (frame_begin_call(vm, &nf, callee, decl, f, argc, 0, at) != 0) return exec_fail_dbg(vm, __LINE__);
                if (frame_enter_sync(vm, &nf) != 0) {
                    frame_release(&nf);
                    return exec_fail_dbg(vm, __LINE__);
                }
                vm->frames[vm->frame_count++] = nf;
                break;
    } while (0);
    return 0;
}

int vm_invokeinterface_slow(Vm *vm, Frame *f, uint16_t idx, CpMethodRes *_mres, uint32_t at) {
    do {
                uint8_t count = f->code[f->pc + 2];
                f->pc += 4;
                PROF_COUNT("invokeinterface(slow path)");
                const char *desc = NULL;
                const char *name = NULL;
                const char *owner = NULL;
                int argc = -1;
                Value irecv = v_null();
                /* 预计算 tag 直跳：state=2 通用接口站点已记录接收者类时，在读取常量池
                   与 desc_arg_slots 之前直接进入链接解析。 */
                if (!vm->trace && _mres && _mres->state == 2 && _mres->kind == 3 &&
                    _mres->name && _mres->desc && _mres->owner && _mres->argc >= 0 &&
                    _mres->ic_generic_ready && _mres->ic_generic_recv) {
                    int _icargc = _mres->argc;
                    if (count == (uint8_t)(_icargc + 1) && f->sp > _icargc) {
                        Value _icr = f->stack[f->sp - 1 - _icargc];
                        if (_icr.kind == VAL_REF) {
                            Obj *_ico = heap_get(vm, _icr.data);
                            if (_ico && _ico->kind == OBJ_INSTANCE && !_ico->is_fake &&
                                _ico->inst_class == _mres->ic_generic_recv) {
                                argc = _icargc;
                                desc = _mres->desc;
                                name = _mres->name;
                                owner = _mres->owner;
                                irecv = _icr;
                                goto iface_generic_resolve;
                            }
                        }
                    }
                }
                desc = NULL;
                name = ref_full(f->clazz, idx, &desc);
                owner = cf_ref_class_name(f->clazz, idx);
                if (!name || !desc || !owner) {
                    fprintf(stderr, "csgv: bad invokeinterface constant\n");
                    return exec_fail_dbg(vm, __LINE__);
                }
                argc = desc_arg_slots(desc);
                if (argc < 0 || count != argc + 1) {
                    fprintf(stderr,
                            "csgv: invokeinterface count %u does not match %s\n",
                            count, desc);
                    return exec_fail_dbg(vm, __LINE__);
                }
                if (f->sp < argc + 1) return exec_fail_dbg(vm, __LINE__);
                /* 已确认走通用链接解析的 state=2 接口调用点：同一非 fake 接收者类下
                   跳过整条 owner/name 特判链（独立守卫字段，不受 fast_tag/pad1 限制）。 */
                if (!vm->trace && _mres && _mres->state == 2 && _mres->kind == 3 &&
                    _mres->ic_generic_ready && f->sp > argc) {
                    Value _irecv0 = f->stack[f->sp - 1 - argc];
                    if (_irecv0.kind == VAL_REF) {
                        Obj *_igo = heap_get(vm, _irecv0.data);
                        if (_igo && _igo->kind == OBJ_INSTANCE && !_igo->is_fake &&
                            _igo->inst_class && _igo->inst_class == _mres->ic_generic_recv)
                            goto iface_generic_resolve;
                    }
                }
                if (!vm->trace && _mres &&
                    (_mres->slow_tag & IFST_BRANCH_MASK) == IFST_SYS_LOGGER)
                    goto iface_sys_logger_body;
                int _ifst_sys_logger = 0;
                if (!vm->trace && _mres && (_mres->slow_tag & IFST_NEG_LOGGER)) {
                    _ifst_sys_logger = 0;
                } else if (strcmp(owner, "java/lang/System$Logger") == 0) {
                    _ifst_sys_logger = 1;
                } else if (_mres) {
                    _mres->slow_tag |= IFST_NEG_LOGGER;
                }
                if (_ifst_sys_logger) {
                    if (_mres && (_mres->slow_tag & IFST_BRANCH_MASK) == 0)
                        _mres->slow_tag |= IFST_SYS_LOGGER;
iface_sys_logger_body: ;
                    f->sp -= argc + 1;
                    char rt = desc_ret_type(desc);
                    if (strcmp(name, "getName") == 0) {
                        int sh = string_alloc(vm, "System", 6);
                        if (sh < 0) return exec_fail_dbg(vm, __LINE__);
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_ref(sh);
                    } else if (rt == 'L' || rt == '[') {
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_null();
                    } else if (rt == 'J') { if (push_long(f, 0) != 0) return exec_fail_dbg(vm, __LINE__); }
                    else if (rt == 'D') { if (push_double(f, 0.0) != 0) return exec_fail_dbg(vm, __LINE__); }
                    else if (rt == 'F') { if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__); f->stack[f->sp++] = v_float(0.0f); }
                    else if (rt != 'V') { if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__); f->stack[f->sp++] = v_int(0); }
                    break;
                }
                irecv = f->stack[f->sp - 1 - argc];
                if (irecv.kind == VAL_REF) {
                    Obj *ipo = heap_get(vm, irecv.data);
                    if (ipo && ipo->kind == OBJ_PROXY &&
                        !(strcmp(name, "getClass") == 0 && argc == 0)) {
                        int pir = proxy_invoke(vm, f, irecv.data, owner, name, desc, argc, at);
                        if (pir == 2) break;
                        if (pir != 0) return exec_fail_dbg(vm, __LINE__);
                        if (_mres && _mres->state == 1) _mres->state = 2;
                        break;
                    }
                    if (ipo && ipo->kind == OBJ_GTYPE) {
                        int gr = gtype_invoke(vm, f, ipo, owner, name, desc, argc);
                        if (gr < 0) return exec_fail_dbg(vm, __LINE__);
                        if (gr > 0) {
                            if (_mres && _mres->state == 1) _mres->state = 2;
                            break;
                        }
                    }
                }
                {
                    Obj *slo = (irecv.kind == VAL_REF) ? heap_get(vm, irecv.data) : NULL;
                    if (slo && slo->kind == OBJ_SERVICE_LOADER) {
                        int slr = service_loader_try_invoke(vm, f, slo, name, argc);
                        if (slr < 0) return exec_fail_dbg(vm, __LINE__);
                        if (slr > 0) break;
                    }
                }
                                if (strcmp(owner, "java/util/stream/Stream") == 0) {
                    Obj *sro = (irecv.kind == VAL_REF) ? heap_get(vm, irecv.data) : NULL;
                    if (sro && sro->kind == OBJ_EMPTY_ITERABLE) {
                        if ((strcmp(name, "map") == 0 || strcmp(name, "flatMap") == 0 || strcmp(name, "filter") == 0 ||
                             strcmp(name, "peek") == 0 || strcmp(name, "limit") == 0 || strcmp(name, "skip") == 0) && argc == 1) {
                            Value keep = irecv;
                            f->sp -= argc + 1;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = keep;
                            break;
                        }
                        if (strcmp(name, "iterator") == 0 && argc == 0) {
                            int ih = heap_alloc(vm, OBJ_EMPTY_ITERATOR);
                            if (ih < 0) return exec_fail_dbg(vm, __LINE__);
                            f->sp -= 1;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ih);
                            break;
                        }
                        if (strcmp(name, "toList") == 0 && argc == 0) {
                            int lh = -1;
                            if (make_string_arraylist(vm, NULL, 0, &lh) != 0) return exec_fail_dbg(vm, __LINE__);
                            f->sp -= 1;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = (lh >= 0) ? v_ref(lh) : v_null();
                            break;
                        }
                        if (strcmp(name, "toArray") == 0 && (argc == 0 || argc == 1)) {
                            int ah = heap_alloc(vm, OBJ_STRING_ARRAY);
                            if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                            Obj *ao = heap_at(vm, ah);
                            ao->length = 0;
                            ao->elem_kind = OBJ_STRING;
                            ao->elem_cls = vm_dup_str("java/lang/String");
                            f->sp -= argc + 1;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ah);
                            break;
                        }
                        if (strcmp(name, "collect") == 0 && argc == 1) {
                            int eh = heap_alloc(vm, OBJ_EMPTY_SET);
                            if (eh < 0) return exec_fail_dbg(vm, __LINE__);
                            f->sp -= argc + 1;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(eh);
                            break;
                        }
                        if ((strcmp(name, "findFirst") == 0 || strcmp(name, "findAny") == 0) && argc == 0) {
                            int oh = alloc_fake_instance(vm, "java/util/Optional");
                            f->sp -= 1;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = (oh >= 0) ? v_ref(oh) : v_null();
                            break;
                        }
                        if (strcmp(name, "count") == 0 && argc == 0) {
                            f->sp -= 1;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(0);
                            break;
                        }
                        if ((strcmp(name, "forEach") == 0 || strcmp(name, "forEachOrdered") == 0) && argc == 1) {
                            /* 空流：不执行 Consumer，直接丢弃接收者与参数 */
                            f->sp -= argc + 1;
                            break;
                        }
                    }
                }
                if (strcmp(owner, "java/lang/module/ModuleFinder") == 0 &&
                    strcmp(name, "findAll") == 0 && argc == 0) {
                    int eh = heap_alloc(vm, OBJ_EMPTY_SET);
                    if (eh < 0) return exec_fail_dbg(vm, __LINE__);
                    f->sp -= 1;
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_ref(eh);
                    break;
                }
                if (getenv("CSG_DEBUG_DISP") && strcmp(owner, "org/apache/catalina/Wrapper") == 0 &&
                    strcmp(name, "addMapping") == 0 && argc == 1) {
                    Value _mv = f->stack[f->sp - 1];
                    const char *_ms = (_mv.kind == VAL_REF) ? value_as_string(vm, &_mv) : NULL;
                    fprintf(stderr, "[map-reg] Wrapper.addMapping(%s)\n", _ms ? _ms : "(null)");
                    fflush(stderr);
                }
                if (getenv("CSG_DEBUG_DISP") &&
                    (strstr(name, "onStartup") || strstr(name, "addServlet") || strstr(name, "addMapping") ||
                     strstr(name, "map") || strstr(name, "service") || strstr(name, "setServlet") ||
                     strstr(owner, "ServletContainerInitializer") || strstr(owner, "TomcatStarter") ||
                     strstr(owner, "DispatcherServlet") || strstr(owner, "ServletContext"))) {
                    Obj *_iro = (irecv.kind == VAL_REF) ? heap_get(vm, irecv.data) : NULL;
                    const char *_rc = (_iro && _iro->inst_class) ? _iro->inst_class->name : "?";
                    fprintf(stderr, "[disp-if] %s.%s%s argc=%d recv=%s\n", owner, name, desc, argc, _rc);
                    fflush(stderr);
                }
#if defined(_WIN32) || defined(__CYGWIN__)
                if (getenv("CSG_EXEC_HACK") && strcmp(owner, "java/util/concurrent/Executor") == 0 &&
                    strcmp(name, "execute") == 0 && argc == 1) {
                    Obj *_rx = (irecv.kind == VAL_REF) ? heap_get(vm, irecv.data) : NULL;
                    const char *_rxc = (_rx && _rx->inst_class && _rx->inst_class->name) ? _rx->inst_class->name : "";
                    if (strstr(_rxc, "netty/util/concurrent/ThreadPerTaskExecutor") == NULL &&
                        strstr(_rxc, "netty/util/concurrent/ThreadExecutorMap") == NULL) {
                        Value _rv = f->stack[f->sp - 1];
                        f->sp -= 2;
                        if (_rv.kind == VAL_REF && heap_get(vm, _rv.data)) {
                            /* J4-C 最小执行器桥接：跳过 ThreadPoolExecutor/AQS，每个任务起一个受调度 Java 线程。 */
                            int th = alloc_fake_instance(vm, "java/lang/Thread");
                            if (th >= 0) {
                                Obj *_to = heap_get(vm, th);
                                if (_to) nio_set_ref_field(vm, _to, "target", _rv.data);
                                csgv_spawn_java_thread(vm, th);
                                if (getenv("CSG_DEBUG_NIO")) {
                                    Obj *_ro = heap_get(vm, _rv.data);
                                    fprintf(stderr, "[nio-exec] spawn task thread=%d runnable=%d cls=%s\n", th, _rv.data,
                                            (_ro && _ro->inst_class && _ro->inst_class->name)?_ro->inst_class->name:"?");
                                    fflush(stderr);
                                }
                            }
                        }
                        break;
                    }
                }
#endif
                if (strcmp(owner, "org/springframework/boot/autoconfigure/AutoConfigurationImportFilter") == 0 &&
                    strcmp(name, "match") == 0 && argc == 2) {
                    /* J4-C：自动配置过滤依赖 ASM 条件元数据；这里让候选清单（当前为显式精简清单）全部进入配置解析。 */
                    Value _cv = f->stack[f->sp - 2];
                    Obj *_co = (_cv.kind == VAL_REF) ? heap_get(vm, _cv.data) : NULL;
                    int _n = (_co && _co->length > 0) ? _co->length : 0;
                    int _ah = heap_alloc(vm, OBJ_BYTE_ARRAY);
                    if (_ah < 0) return exec_fail_dbg(vm, __LINE__);
                    Obj *_ao = heap_at(vm, _ah);
                    _ao->length = _n;
                    _ao->ints = calloc((size_t)(_n > 0 ? _n : 1), sizeof(int32_t));
                    if (!_ao->ints) return exec_fail_dbg(vm, __LINE__);
                    for (int _i = 0; _i < _n; _i++) _ao->ints[_i] = 1;
                    if (getenv("CSG_DEBUG_DISP")) { fprintf(stderr, "[autoconf-filter] match n=%d -> all true\n", _n); fflush(stderr); }
                    f->sp -= argc + 1;
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_ref(_ah);
                    break;
                }
                if (strcmp(owner, "org/springframework/boot/autoconfigure/template/TemplateAvailabilityProvider") == 0 &&
                    strcmp(name, "isTemplateAvailable") == 0 && argc == 4) {
                    /* J4-C：模板探测走 @ConfigurationProperties Binder；当前样例无模板，直接返回 false 避免无关绑定路径。 */
                    f->sp -= argc + 1;
                    f->stack[f->sp++] = v_int(0);
                    break;
                }
                if ((strcmp(owner, "java/nio/channels/NetworkChannel") == 0 ||
                     strcmp(owner, "java/nio/channels/ServerSocketChannel") == 0 ||
                     strcmp(owner, "java/nio/channels/SocketChannel") == 0) &&
                    strcmp(name, "getLocalAddress") == 0 && argc == 0) {
                    int _port = 8080;
                    Obj *_co = (irecv.kind == VAL_REF) ? heap_get(vm, irecv.data) : NULL;
                    if (_co && _co->native_fd > 0) _port = _co->native_fd;
                    f->sp--;
                    int _h = nio_new_inet_addr(vm, _port);
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = (_h >= 0) ? v_ref(_h) : v_null();
                    break;
                }
                if (strcmp(owner, "org/apache/catalina/Wrapper") == 0 &&
                    strcmp(name, "load") == 0 && strcmp(desc, "()V") == 0) {
                    f->sp -= argc + 1;
                    break;
                }
                /* 已移除 ProtocolHandler.start / WebServer.start 兜底拦截，走真实 Tomcat 启动路径 */
                if ((strcmp(owner, "org/apache/commons/logging/Log") == 0 || strcmp(owner, "org/apache/juli/logging/Log") == 0) &&
                    (strcmp(name, "info") == 0 || strcmp(name, "warn") == 0 ||
                     strcmp(name, "error") == 0 || strcmp(name, "fatal") == 0) &&
                    argc >= 1 && desc && desc[strlen(desc) - 1] == 'V') {
                    const char *level = "INFO";
                    const char *message = NULL;
                    char message_buf[8192];
                    if (strcmp(name, "warn") == 0) level = "WARN";
                    else if (strcmp(name, "error") == 0 || strcmp(name, "fatal") == 0) level = "ERROR";
                    for (int ai = 0; ai < argc && !message; ai++) {
                        Value av = f->stack[f->sp - argc + ai];
                        if (av.kind != VAL_REF) continue;
                        Obj *ao = heap_get(vm, av.data);
                        if (!ao || !string_is_object(ao)) continue;
                        const char *s = value_as_string(vm, &av);
                        if (s && *s) {
                            snprintf(message_buf, sizeof(message_buf), "%s", s);
                            message = message_buf;
                        }
                    }
                    if (message) csg_log_emit(vm, f, NULL, level, message);
                    f->sp -= argc + 1;
                    break;
                }
                if ((strcmp(owner, "org/apache/commons/logging/Log") == 0 || strcmp(owner, "org/apache/juli/logging/Log") == 0) &&
                    (strcmp(name, "isDebugEnabled") == 0 || strcmp(name, "isTraceEnabled") == 0) &&
                    desc[0] == '(' && desc[1] == ')') {
                    f->sp -= argc + 1;
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_int(0);
                    break;
                }
                if ((strcmp(owner, "java/util/Set") == 0 || strcmp(owner, "java/util/Collection") == 0) &&
                    strcmp(name, "iterator") == 0 && strcmp(desc, "()Ljava/util/Iterator;") == 0) {
                    Obj *iro = irecv.kind == VAL_REF ? heap_get(vm, irecv.data) : NULL;
                    if (iro && iro->kind == OBJ_NIO_KEY_SET) {
                        int ih = nio_make_key_iter(vm, irecv.data);
                        f->sp -= argc + 1;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = (ih >= 0) ? v_ref(ih) : v_null();
                        break;
                    }
                    if (iro && iro->text && strcmp(iro->text, "EMPTY_SET") == 0) {
                        f->sp -= argc + 1;
                        int ih = alloc_fake_instance(vm, "java/util/Iterator");
                        if (ih >= 0) {
                            Obj *io = heap_get(vm, ih);
                            if (io) { io->text = (char*)memcpy(malloc(9), "EMPTY_IT", 9); io->text_owned = 1; }
                        }
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = (ih >= 0) ? v_ref(ih) : v_null();
                        break;
                    }
                }
                if (strcmp(owner, "java/util/Iterator") == 0) {
                    Obj *iro = irecv.kind == VAL_REF ? heap_get(vm, irecv.data) : NULL;
                    if (iro && iro->kind == OBJ_NIO_ITER) {
                        if (strcmp(name, "hasNext") == 0 && argc == 0) {
                            f->sp -= argc + 1;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(iro->native_fd < iro->length);
                            break;
                        }
                        if (strcmp(name, "next") == 0 && argc == 0) {
                            int kh = -1;
                            if (iro->native_fd < iro->length && iro->ints) {
                                kh = iro->ints[iro->native_fd++];
                                iro->native_aux = kh;
                            }
                            f->sp -= argc + 1;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = (kh >= 0) ? v_ref(kh) : v_null();
                            break;
                        }
                        if (strcmp(name, "remove") == 0 && argc == 0) {
                            /* 真实 NIO：remove 只从 selectedKeys 快照移除，不影响 key.readyOps；
                               readyOps 由下一次 select 重新计算。 */
                            iro->native_aux = -1;
                            f->sp -= argc + 1;
                            break;
                        }
                    }
                    if (iro && iro->text && strcmp(iro->text, "EMPTY_IT") == 0 &&
                        strcmp(name, "hasNext") == 0 && strcmp(desc, "()Z") == 0) {
                        f->sp -= argc + 1;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_int(0);
                        break;
                    }
                }
                if ((strcmp(owner, "java/util/Set") == 0 || strcmp(owner, "java/util/Collection") == 0) &&
                    (strcmp(name, "size") == 0 || strcmp(name, "isEmpty") == 0) && argc == 0) {
                    Obj *iro = irecv.kind == VAL_REF ? heap_get(vm, irecv.data) : NULL;
                    if (iro && iro->kind == OBJ_NIO_KEY_SET) {
                        int _v = (strcmp(name, "size") == 0) ? iro->length : (iro->length == 0);
                        f->sp -= argc + 1;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_int(_v);
                        break;
                    }
                }
                if ((strcmp(owner, "java/util/Set") == 0 || strcmp(owner, "java/util/Collection") == 0) &&
                    strcmp(name, "clear") == 0 && argc == 0) {
                    Obj *iro = irecv.kind == VAL_REF ? heap_get(vm, irecv.data) : NULL;
                    if (iro && iro->kind == OBJ_NIO_KEY_SET) {
                        iro->length = 0;
                        f->sp -= argc + 1;
                        break;
                    }
                }
                if (strcmp(owner, "java/lang/management/RuntimeMXBean") == 0 &&
                    strcmp(name, "getInputArguments") == 0 &&
                    strcmp(desc, "()Ljava/util/List;") == 0) {
                    f->sp -= argc + 1;
                    int lh = -1;
                    if (make_string_arraylist(vm, NULL, 0, &lh) != 0) return exec_fail_dbg(vm, __LINE__);
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = (lh >= 0) ? v_ref(lh) : v_null();
                    break;
                }
                if (strcmp(owner, "java/lang/management/RuntimeMXBean") == 0 &&
                    strcmp(name, "getClassPath") == 0 && strcmp(desc, "()Ljava/lang/String;") == 0) {
                    f->sp -= argc + 1;
                    const char *cp = NULL;
                    Obj *iro = irecv.kind == VAL_REF ? heap_get(vm, irecv.data) : NULL;
                    if (iro && iro->text) cp = iro->text;
                    int sh = cp ? heap_new_string(vm, cp, strlen(cp)) : -1;
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = (sh >= 0) ? v_ref(sh) : v_null();
                    break;
                }
                if (strcmp(owner, "java/lang/management/MemoryMXBean") == 0 && argc == 0 &&
                    (strcmp(name, "getHeapMemoryUsage") == 0 ||
                     strcmp(name, "getNonHeapMemoryUsage") == 0) &&
                    strstr(desc, "Ljava/lang/management/MemoryUsage;") != NULL) {
                    f->sp -= argc + 1;
                    int uh = alloc_fake_instance(vm, "java/lang/management/MemoryUsage");
                    if (uh < 0) return exec_fail_dbg(vm, __LINE__);
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_ref(uh);
                    break;
                }
                if (!vm->trace && _mres &&
                    (_mres->slow_tag & IFST_BRANCH_MASK) == IFST_MGMT_BEAN &&
                    irecv.kind == VAL_REF)
                    goto iface_mgmt_bean_body;
                int _ifst_mgmt_owner = 0;
                if (!vm->trace && _mres && (_mres->slow_tag & IFST_NEG_MGMT)) {
                    _ifst_mgmt_owner = 0;
                } else if (strncmp(owner, "java/lang/management/", 21) == 0) {
                    _ifst_mgmt_owner = 1;
                } else if (_mres) {
                    _mres->slow_tag |= IFST_NEG_MGMT;
                }
                if (irecv.kind == VAL_REF && argc == 0 && desc && desc[0] == '(' &&
                    desc[1] == ')' && _ifst_mgmt_owner &&
                    (strncmp(name, "get", 3) == 0 || strncmp(name, "is", 2) == 0)) {
                    if (_mres && (_mres->slow_tag & IFST_BRANCH_MASK) == 0)
                        _mres->slow_tag |= IFST_MGMT_BEAN;
iface_mgmt_bean_body: ;
                    if (strstr(owner, "MXBean") != NULL) {
                        char rt = desc[2];
                        int handled = 1;
                        int ah = -1;
                        f->sp -= argc + 1;
                        if (rt == 'I' || rt == 'Z' || rt == 'B' || rt == 'C' || rt == 'S') {
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(0);
                        } else if (rt == 'J') {
                            if (push_long(f, 0) != 0) return exec_fail_dbg(vm, __LINE__);
                        } else if (rt == 'D') {
                            if (push_double(f, 0.0) != 0) return exec_fail_dbg(vm, __LINE__);
                        } else if (rt == 'F') {
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_float(0.0f);
                        } else if (rt == '[') {
                            const char *acls = "java/lang/Object";
                            char abuf[256];
                            if (desc[3] == 'J') acls = "long";
                            else if (desc[3] == 'I') acls = "int";
                            else if (desc[3] == 'D') acls = "double";
                            else if (desc[3] == 'F') acls = "float";
                            else if (desc[3] == 'B') acls = "byte";
                            else if (desc[3] == 'Z') acls = "boolean";
                            else if (desc[3] == 'C') acls = "char";
                            else if (desc[3] == 'S') acls = "short";
                            else if (desc[3] == 'L') {
                                const char *e = strchr(desc + 4, ';');
                                if (e) {
                                    size_t n = (size_t)(e - (desc + 4));
                                    if (n >= sizeof(abuf)) n = sizeof(abuf) - 1;
                                    memcpy(abuf, desc + 4, n); abuf[n] = 0;
                                    acls = abuf;
                                }
                            }
                            ah = reflect_new_array(vm, acls, 0);
                            if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ah);
                        } else if (strstr(desc, "Ljava/util/List;") != NULL) {
                            int lh = -1;
                            if (make_string_arraylist(vm, NULL, 0, &lh) != 0)
                                return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(lh);
                        } else {
                            handled = 0;
                            f->sp += argc + 1;
                        }
                        if (handled) break;
                    }
                }
                if (getenv("CSG_DEBUG_BEANS") && (strstr(name, "publishEvent") || strcmp(name, "isRunning") == 0 ||
                    strstr(name, "onRefresh") || strstr(name, "EventListener") || strstr(name, "addApplicationListener") ||
                    strstr(name, "ready") || strstr(name, "getApplicationListeners"))) {
                    Obj *dr = irecv.kind == VAL_REF ? heap_get(vm, irecv.data) : NULL;
                    fprintf(stderr, "[iface] owner=%s name=%s recv=%s\n", owner, name, (dr && dr->inst_class) ? dr->inst_class->name : "?");
                }
                if (strcmp(owner, "org/springframework/core/io/support/ResourcePatternResolver") == 0 &&
                    strcmp(name, "getResources") == 0 && argc == 1) {
                    Value rarg = f->stack[f->sp - 1];
                    const char *pat = (rarg.kind == VAL_REF) ? value_as_string(vm, &rarg) : NULL;
                    f->sp -= argc + 1;
                    int rah = -1;
                    if (make_classpath_resources(vm, pat ? pat : "", &rah) != 0) return exec_fail_dbg(vm, __LINE__);
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_ref(rah);
                    break;
                }
                if (getenv("CSG_DEBUG_MAP") && strcmp(name, "put") == 0 && irecv.kind == VAL_REF) {
                    Obj *mro2 = heap_get(vm, irecv.data);
                    if (mro2 && mro2->inst_class && strstr(mro2->inst_class->name, "AnnotationAttributes")) {
                        Value kv2 = f->stack[f->sp - argc];
                        const char *ks2 = kv2.kind == VAL_REF ? value_as_string(vm, &kv2) : "?";
                        Value vv2 = f->stack[f->sp - 1];
                        Obj *vo2 = vv2.kind == VAL_REF ? heap_get(vm, vv2.data) : NULL;
                        fprintf(stderr, "[AA-put] key=%s vkind=%d vh=%d okind=%d el=%s len=%d\n", ks2?ks2:"?", (int)vv2.kind, (int)vv2.data, vo2?(int)vo2->kind:-1, (vo2&&vo2->elem_cls)?vo2->elem_cls:"-", vo2?vo2->length:-1);
                    }
                }
                if (getenv("CSG_DEBUG_BEANS") && (strcmp(name, "registerBeanDefinitions") == 0 || strcmp(name, "processImports") == 0)) {
                    Obj *iro = irecv.kind == VAL_REF ? heap_get(vm, irecv.data) : NULL;
                    const char *icn = (iro && iro->inst_class) ? iro->inst_class->name : "?";
                    fprintf(stderr, "[call-%s] recv=%s owner=%s\n", name, icn, owner);
                }
                if (getenv("CSG_DEBUG_BEANS") && strcmp(name, "registerBeanDefinition") == 0 && argc >= 1) {
                    Value kv = f->stack[f->sp - argc];
                    const char *ks = kv.kind == VAL_REF ? value_as_string(vm, &kv) : "?";
                    fprintf(stderr, "[regbean] %s desc=%s\n", ks ? ks : "?", desc);
                }
                if (getenv("CSG_DEBUG_MAP") &&
                    (strcmp(name, "put") == 0 || strcmp(name, "get") == 0) && f->sp >= argc + 1) {
                    Obj *mro = irecv.kind == VAL_REF ? heap_get(vm, irecv.data) : NULL;
                    const char *mn = (mro && mro->inst_class) ? mro->inst_class->name : "?";
                    Value kv = f->stack[f->sp - argc];
                    const char *ks = (kv.kind == VAL_REF) ? value_as_string(vm, &kv) : "?";
                    if (ks && (strcmp(ks, "name") == 0 || strcmp(ks, "value") == 0)) {
                        fprintf(stderr, "[map-%s] owner=%s recv=%s h=%d k=%s kh=%d", name, owner, mn, irecv.data, ks, kv.kind==VAL_REF?kv.data:-1);
                        if (strcmp(name, "put") == 0) { Value vv = f->stack[f->sp - 1]; Obj *vo = vv.kind==VAL_REF?heap_get(vm,vv.data):NULL; fprintf(stderr, " vkind=%d vdata=%d okind=%d el=%s len=%d", (int)vv.kind, (int)vv.data, vo?(int)vo->kind:-1, (vo&&vo->elem_cls)?vo->elem_cls:"-", vo?vo->length:-1); }
                        fprintf(stderr, "\n");
                    }
                }
                if (irecv.kind == VAL_REF) {
                    Obj *io = heap_get(vm, irecv.data);
                    if (io && io->kind == OBJ_PATH &&
                        (strcmp(owner, "java/nio/file/Path") == 0 ||
                         strcmp(owner, "java/lang/Object") == 0 ||
                         strcmp(owner, "java/lang/Comparable") == 0)) {
                        int psl = desc_arg_slots(desc);
                        if (f->sp < psl + 1) return exec_fail_dbg(vm, __LINE__);
                        if (strcmp(name, "toFile") == 0 && psl == 0) {
                            f->sp--;
                            int fh = -1;
                            if (make_file_instance(vm, io->text ? io->text : "", &fh) != 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = fh >= 0 ? v_ref(fh) : v_null();
                            break;
                        }
                        if ((strcmp(name, "toString") == 0 || strcmp(name, "getPath") == 0) && psl == 0) {
                            f->sp--;
                            const char *ps = io->text ? io->text : "";
                            int sh = string_alloc(vm, ps, strlen(ps));
                            if (sh < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(sh);
                            break;
                        }
                        if ((strcmp(name, "toAbsolutePath") == 0 || strcmp(name, "normalize") == 0) && psl == 0) {
                            break; /* 原样返回接收者 */
                        }
                        if (strcmp(name, "resolve") == 0 && psl == 1) {
                            Value ov = f->stack[f->sp - 1];
                            const char *os = value_path_text(vm, &ov);
                            f->sp -= psl + 1;
                            char jb[2048];
                            snprintf(jb, sizeof(jb), "%s\\%s", io->text ? io->text : "", os ? os : "");
                            int ph = make_path_obj(vm, jb);
                            if (ph < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ph);
                            break;
                        }
                        if (strcmp(name, "getFileName") == 0 && psl == 0) {
                            f->sp--;
                            const char *ps = io->text ? io->text : "";
                            const char *b1 = strrchr(ps, '\\');
                            const char *b2 = strrchr(ps, '/');
                            const char *base = (b1 > b2) ? b1 : b2;
                            int ph = make_path_obj(vm, base ? base + 1 : ps);
                            if (ph < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ph);
                            break;
                        }
                        if ((strcmp(name, "getParent") == 0) && psl == 0) {
                            f->sp--;
                            const char *ps = io->text ? io->text : "";
                            const char *b1 = strrchr(ps, '\\');
                            const char *b2 = strrchr(ps, '/');
                            const char *base = (b1 > b2) ? b1 : b2;
                            char pb[2048];
                            if (base && base != ps) {
                                size_t plen = (size_t)(base - ps);
                                if (plen >= sizeof(pb)) plen = sizeof(pb) - 1;
                                memcpy(pb, ps, plen); pb[plen] = 0;
                                int ph = make_path_obj(vm, pb);
                                if (ph < 0) return exec_fail_dbg(vm, __LINE__);
                                if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                f->stack[f->sp++] = v_ref(ph);
                            } else {
                                if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                f->stack[f->sp++] = (base == ps) ? v_null() : v_null();
                            }
                            break;
                        }
                        if (strcmp(name, "equals") == 0 && psl == 1) {
                            Value ov = f->stack[f->sp - 1];
                            f->sp -= 2;
                            const char *os = value_path_text(vm, &ov);
                            int eq = (os && io->text && strcmp(io->text, os) == 0) ? 1 : 0;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(eq);
                            break;
                        }
                        if (strcmp(name, "hashCode") == 0 && psl == 0) {
                            f->sp--;
                            unsigned phh = 5381u;
                            for (const char *pq = io->text ? io->text : ""; *pq; pq++) phh = phh * 33u + (unsigned char)*pq;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int((int32_t)(phh & 0x7fffffff));
                            break;
                        }
                        if ((strcmp(name, "startsWith") == 0 || strcmp(name, "endsWith") == 0) && psl == 1) {
                            Value ov = f->stack[f->sp - 1];
                            f->sp -= 2;
                            const char *os = value_path_text(vm, &ov);
                            const char *ps = io->text ? io->text : "";
                            int r = 0;
                            if (os && os[0]) {
                                size_t ol = strlen(os), tl = strlen(ps);
                                if (strcmp(name, "startsWith") == 0) r = (ol <= tl && strncmp(ps, os, ol) == 0);
                                else r = (ol <= tl && strcmp(ps + tl - ol, os) == 0);
                            }
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(r);
                            break;
                        }
                        Value pz2; memset(&pz2, 0, sizeof(pz2));
                        if (strcmp(name, "toUri") == 0) {
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_null();
                            break;
                        }
                    }
                    if (io && io->kind == OBJ_ANNOTATION) {
                        Value args[4]; int n = 0;
                        if (pop_method_args(f, desc, args, &n) != 0) return exec_fail_dbg(vm, __LINE__);
                        f->sp--;
                        if (strcmp(name, "annotationType") == 0 && n == 0) {
                            int ch = intern_class_obj(vm, io->elem_cls ? io->elem_cls : "java/lang/annotation/Annotation");
                            if (ch < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ch);
                            break;
                        }
                        if (strcmp(name, "hashCode") == 0 && n == 0) {
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int((int32_t)io->length);
                            break;
                        }
                        if (strcmp(name, "equals") == 0 && n == 1) {
                            int eq = 0;
                            if (args[0].kind == VAL_REF) {
                                Obj *oo = heap_get(vm, args[0].data);
                                if (oo && oo->kind == OBJ_ANNOTATION && oo->elem_cls && io->elem_cls &&
                                    strcmp(oo->elem_cls, io->elem_cls) == 0) eq = 1;
                            }
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(eq);
                            break;
                        }
                        {
                            const char *rp = strchr(desc, ')');
                            rp = rp ? rp + 1 : "V";
                            LoadedClass *alc = (io->elem_cls && vm->loader) ? cl_load(vm->loader, io->elem_cls) : NULL;
                            int mmi = -1;
                            if (alc) {
                                for (uint16_t mi = 0; mi < alc->cf.methods_count; mi++) {
                                    const char *mn = cf_utf8(&alc->cf, alc->cf.methods[mi].name_index);
                                    if (mn && strcmp(mn, name) == 0) { mmi = (int)mi; break; }
                                }
                            }
                            int used = push_annotation_result(vm, f, io, name, rp, alc, mmi, 0);
                            if (used == 0) break;
                            if (used < 0) return exec_fail_dbg(vm, __LINE__);
                            if (push_default_for_desc(vm, f, rp) != 0) return exec_fail_dbg(vm, __LINE__);
                        }
                        break;
                    }
                    if (io && io->kind == OBJ_CLASS &&
                        (strcmp(name, "getDeclaredAnnotations") == 0 || strcmp(name, "getAnnotations") == 0 ||
                         strcmp(name, "getAnnotationsByType") == 0 ||
                         strcmp(name, "getAnnotation") == 0 || strcmp(name, "getDeclaredAnnotation") == 0 ||
                         strcmp(name, "isAnnotationPresent") == 0)) {
                        Value args[4]; int n = 0;
                        if (pop_method_args(f, desc, args, &n) != 0) return exec_fail_dbg(vm, __LINE__);
                        f->sp--; /* class receiver */
                        const char *raw = io->text ? io->text : "";
                        LoadedClass *self = (raw[0] != '[' && vm->loader) ? cl_load(vm->loader, raw) : NULL;
                        if (strcmp(name, "getDeclaredAnnotations") == 0 || strcmp(name, "getAnnotations") == 0) {
                            int ah = build_annotation_array(vm, self, 0, 0);
                            if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ah);
                            break;
                        }
                        if (strcmp(name, "getAnnotationsByType") == 0) {
                            const char *want0 = "";
                            if (args[0].kind == VAL_REF) {
                                Obj *co = heap_get(vm, args[0].data);
                                if (co && co->kind == OBJ_CLASS && co->text) want0 = co->text;
                            }
                            int full = build_annotation_array(vm, self, 0, 0);
                            int ah = filter_annotation_array_by_type(vm, full, want0);
                            if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ah);
                            break;
                        }
                        int found = -1;
                        const char *want = "";
                        if (args[0].kind == VAL_REF) {
                            Obj *co = heap_get(vm, args[0].data);
                            if (co && co->kind == OBJ_CLASS && co->text) want = co->text;
                        }
                        int arr_h = build_annotation_array(vm, self, 0, 0);
                        Obj *aaa = arr_h >= 0 ? heap_get(vm, arr_h) : NULL;
                        for (int ii = 0; aaa && ii < aaa->length; ii++) {
                            Obj *ann = heap_get(vm, aaa->refs[ii]);
                            if (ann && ann->elem_cls && strcmp(ann->elem_cls, want) == 0) {
                                found = aaa->refs[ii]; break;
                            }
                        }
                        if (strcmp(name, "isAnnotationPresent") == 0) {
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(found >= 0);
                        } else {
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = found >= 0 ? v_ref(found) : v_null();
                        }
                        break;
                    }
                    if (io && io->kind == OBJ_INSTANCE &&
                        (strcmp(owner, "org/springframework/core/io/Resource") == 0 ||
                         strcmp(owner, "org/springframework/core/io/ClassPathResource") == 0 ||
                         strcmp(owner, "org/springframework/core/io/InputStreamSource") == 0) &&
                        strcmp(name, "exists") == 0 && argc == 0) {
                        const char *pth = obj_string_field(vm, io, "org/springframework/core/io/ClassPathResource", "path");
                        f->sp--;
                        int ex = 0;
                        if (pth) {
                            if (strstr(pth, ".class")) {
                                char bin[512]; size_t k = 0; const char *pp = pth;
                                while (*pp == '/') pp++;
                                while (*pp && k + 1 < sizeof(bin)) {
                                    if (strncmp(pp, ".class", 6) == 0 && (pp[6] == 0 || pp[6] == '/')) break;
                                    bin[k++] = *pp++;
                                }
                                bin[k] = 0;
                                uint8_t *cd = NULL; size_t cl = 0;
                                if (vm->classpath && cp_read_class(vm->classpath, bin, &cd, &cl) == 0 && cd) ex = 1;
                                free(cd);
                            } else ex = classpath_file_exists(vm, pth);
                        }
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_int(ex);
                        break;
                    }
                    if (io && io->kind == OBJ_INSTANCE &&
                        (strcmp(owner, "org/springframework/core/io/Resource") == 0 ||
                         strcmp(owner, "org/springframework/core/io/ClassPathResource") == 0 ||
                         strcmp(owner, "org/springframework/core/io/InputStreamSource") == 0) &&
                        strcmp(name, "getInputStream") == 0 && argc == 0) {
                        const char *pth = obj_string_field(vm, io, "org/springframework/core/io/ClassPathResource", "path");
                        if (getenv("CSG_DEBUG_RES")) fprintf(stderr, "[res-iface] owner=%s recv=%s pth=%s\n", owner, io->inst_class?io->inst_class->name:"?", pth?pth:"(null)");
                        if (pth) {
                            uint8_t *cdata = NULL; size_t clen = 0; int got = -1;
                            if (strstr(pth, ".class")) {
                                char bin[512]; size_t k = 0;
                                const char *pp = pth;
                                while (*pp == '/') pp++;
                                while (*pp && k + 1 < sizeof(bin)) {
                                    if (strncmp(pp, ".class", 6) == 0 && (pp[6] == 0 || pp[6] == '/')) break;
                                    bin[k++] = *pp++;
                                }
                                bin[k] = 0;
                                if (vm->classpath && cp_read_class(vm->classpath, bin, &cdata, &clen) == 0 && cdata) got = 0;
                            } else {
                                got = read_classpath_file(vm, pth, &cdata, &clen);
                            }
                            if (got == 0 && cdata) {
                                Value args[4]; int n = 0;
                                if (pop_method_args(f, desc, args, &n) != 0) return exec_fail_dbg(vm, __LINE__);
                                f->sp--; /* receiver */
                                int ish = make_byte_array_input_stream(vm, cdata, clen);
                                free(cdata);
                                if (ish < 0) return exec_fail_dbg(vm, __LINE__);
                                if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                f->stack[f->sp++] = v_ref(ish);
                                break;
                            }
                            free(cdata);
                        }
                    }
                    if (io && (io->kind == OBJ_FIELD || io->kind == OBJ_METHOD || io->kind == OBJ_CONSTRUCTOR)) {
                        Value args[4]; int n = 0;
                        if (pop_method_args(f, desc, args, &n) != 0) return exec_fail_dbg(vm, __LINE__);
                        f->sp--; /* object receiver */
                        if ((strcmp(name, "toString") == 0 || strcmp(name, "hashCode") == 0) && n == 0) {
                            if (strcmp(name, "hashCode") == 0) {
                                int hv = (io->kind == OBJ_METHOD || io->kind == OBJ_CONSTRUCTOR)
                                             ? reflect_exec_hash(io) : 0;
                                if (io->kind == OBJ_FIELD) {
                                    unsigned fh = 5381u;
                                    const char *fps[3] = { io->elem_cls ? io->elem_cls : "",
                                                           io->text ? io->text : "",
                                                           io->field_desc ? io->field_desc : "" };
                                    for (int fp = 0; fp < 3; fp++)
                                        for (const char *fq = fps[fp]; fq && *fq; fq++) fh = fh * 33u + (unsigned char)*fq;
                                    hv = (int)(fh & 0x7fffffffu);
                                }
                                if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                f->stack[f->sp++] = v_int(hv);
                            } else {
                                char mtb[640];
                                snprintf(mtb, sizeof(mtb), "%s.%s", io->elem_cls ? io->elem_cls : "?",
                                         io->text ? io->text : "?");
                                int msh = string_alloc(vm, mtb, strlen(mtb));
                                if (msh < 0) return exec_fail_dbg(vm, __LINE__);
                                if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                f->stack[f->sp++] = v_ref(msh);
                            }
                            break;
                        }
                        if (strcmp(name, "equals") == 0 && n == 1) {
                            Obj *oth = (args[0].kind == VAL_REF) ? heap_get(vm, args[0].data) : NULL;
                            int eq = 0;
                            if ((io->kind == OBJ_METHOD || io->kind == OBJ_CONSTRUCTOR) && oth &&
                                (oth->kind == OBJ_METHOD || oth->kind == OBJ_CONSTRUCTOR))
                                eq = reflect_exec_equal(vm, io, oth);
                            else eq = (oth == io);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(eq);
                            break;
                        }
                        if (strcmp(name, "getDeclaringClass") == 0 && n == 0) {
                            int ch = intern_class_obj(vm, io->elem_cls ? io->elem_cls : "");
                            if (ch < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ch);
                            break;
                        }
                        if (strcmp(name, "getName") == 0 && n == 0) {
                            const char *fn = io->text ? io->text : "";
                            int sh = intern_string_text(vm, fn);
                            if (sh < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(sh);
                            break;
                        }
                        if ((strcmp(name, "getModifiers") == 0 || strcmp(name, "isSynthetic") == 0) && n == 0) {
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            int mv = (int32_t)io->cp_index;
                            if (strcmp(name, "isSynthetic") == 0) mv = (mv & 0x1000) ? 1 : 0;
                            f->stack[f->sp++] = v_int(mv);
                            break;
                        }
                        if ((strcmp(name, "getDeclaredAnnotations") == 0 || strcmp(name, "getAnnotations") == 0 ||
                             strcmp(name, "getParameterAnnotations") == 0) && n == 0) {
                            int ah;
                            if (io->kind == OBJ_METHOD && strcmp(name, "getParameterAnnotations") == 0) {
                                LoadedClass *mlc = io->owner_lc ? io->owner_lc :
                                    ((io->elem_cls && vm->loader) ? cl_load(vm->loader, io->elem_cls) : NULL);
                                ah = build_parameter_annotations_matrix(vm, mlc, 1, io->length,
                                        count_desc_params(io->field_desc));
                            } else if (io->kind == OBJ_METHOD) {
                                LoadedClass *mlc = io->owner_lc ? io->owner_lc :
                                    ((io->elem_cls && vm->loader) ? cl_load(vm->loader, io->elem_cls) : NULL);
                                ah = mlc ? build_annotation_array(vm, mlc, 1, io->length) : make_empty_annotation_array(vm);
                            } else if (io->kind == OBJ_FIELD) {
                                LoadedClass *flc = (io->elem_cls && vm->loader) ? cl_load(vm->loader, io->elem_cls) : NULL;
                                ah = flc ? build_annotation_array(vm, flc, 2, io->length) : make_empty_annotation_array(vm);
                            } else ah = make_empty_annotation_array(vm);
                            if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ah);
                            break;
                        }
                        if ((strcmp(name, "getAnnotation") == 0 || strcmp(name, "getDeclaredAnnotation") == 0 ||
                             strcmp(name, "isAnnotationPresent") == 0) && n == 1) {
                            int found = -1;
                            const char *want = "";
                            if (args[0].kind == VAL_REF) { Obj *co = heap_get(vm, args[0].data); if (co && co->kind == OBJ_CLASS && co->text) want = co->text; }
                            if (io->kind == OBJ_METHOD || io->kind == OBJ_FIELD) {
                                LoadedClass *mlc = (io->elem_cls && vm->loader) ? cl_load(vm->loader, io->elem_cls) : NULL;
                                int arr_h = mlc ? build_annotation_array(vm, mlc, io->kind == OBJ_FIELD ? 2 : 1, io->length) : -1;
                                Obj *aaa = arr_h >= 0 ? heap_get(vm, arr_h) : NULL;
                                for (int ii = 0; aaa && ii < aaa->length; ii++) {
                                    Obj *ann = heap_get(vm, aaa->refs[ii]);
                                    if (ann && ann->elem_cls && strcmp(ann->elem_cls, want) == 0) { found = aaa->refs[ii]; break; }
                                }
                            }
                            if (strcmp(name, "isAnnotationPresent") == 0) {
                                if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                f->stack[f->sp++] = v_int(found >= 0);
                            } else {
                                if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                f->stack[f->sp++] = found >= 0 ? v_ref(found) : v_null();
                            }
                            break;
                        }
                        Value z; memset(&z, 0, sizeof(z));
                        if (push_typed_result(f, desc_ret_type(desc), z) != 0) return exec_fail_dbg(vm, __LINE__);
                        break;
                    }
                    if (io && io->kind == OBJ_PARAMETER &&
                        (strcmp(owner, "java/lang/reflect/Parameter") == 0 ||
                         strcmp(owner, "java/lang/reflect/AnnotatedElement") == 0 ||
                         strcmp(owner, "java/lang/Object") == 0)) {
                        Value pargs[4]; int pn = 0;
                        if (pop_method_args(f, desc, pargs, &pn) != 0) return exec_fail_dbg(vm, __LINE__);
                        f->sp--; /* Parameter receiver */
                        char rt = desc_ret_type(desc);
                        if (strcmp(name, "getDeclaringExecutable") == 0 && pn == 0) {
                            int eh = io->native_fd;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = (eh >= 0 && heap_get(vm, eh)) ? v_ref(eh) : v_null();
                            break;
                        }
                        if (strcmp(name, "getDeclaringClass") == 0 && pn == 0) {
                            int ch = intern_class_obj(vm, io->elem_cls ? io->elem_cls : "");
                            if (ch < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ch);
                            break;
                        }
                        if (strcmp(name, "getName") == 0 && pn == 0) {
                            int np = 0;
                            const char *pnm = parameter_reflect_name(vm, io, &np);
                            char nb[64];
                            if (!pnm) {
                                snprintf(nb, sizeof(nb), "arg%d", io->native_aux);
                                pnm = nb;
                            }
                            int sh = intern_string_text(vm, pnm);
                            if (sh < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(sh);
                            break;
                        }
                        if ((strcmp(name, "isNamePresent") == 0 || strcmp(name, "isImplicit") == 0 ||
                             strcmp(name, "isSynthetic") == 0 || strcmp(name, "getModifiers") == 0) && pn == 0) {
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            int np = 0;
                            if (strcmp(name, "isNamePresent") == 0)
                                parameter_reflect_name(vm, io, &np);
                            f->stack[f->sp++] = v_int(np);
                            break;
                        }
                        if ((strcmp(name, "getType") == 0 || strcmp(name, "getParameterizedType") == 0 ||
                             strcmp(name, "getGenericType") == 0 || strcmp(name, "getAnnotatedType") == 0) && pn == 0) {
                            char pd[256], cb[300]; cb[0] = 0;
                            if (param_desc_at(io->field_desc, io->native_aux, pd, sizeof(pd)) == 0)
                                desc_to_class_name(pd, cb, sizeof(cb));
                            if (!cb[0]) strcpy(cb, "java/lang/Object");
                            int vh = -1;
                            if (strcmp(name, "getAnnotatedType") == 0) {
                                vh = heap_alloc(vm, OBJ_ANNOTATED_TYPE);
                                if (vh < 0) return exec_fail_dbg(vm, __LINE__);
                                Obj *at = heap_at(vm, vh);
                                at->elem_cls = vm_dup_str(cb);
                                int tah = build_parameter_type_annotations(vm, io);
                                if (tah < 0) return exec_fail_dbg(vm, __LINE__);
                                at->native_aux = tah;
                            } else if (strcmp(name, "getParameterizedType") == 0 ||
                                       strcmp(name, "getGenericType") == 0) {
                                LoadedClass *plc = (io->elem_cls && vm->loader) ? cl_load(vm->loader, io->elem_cls) : NULL;
                                vh = make_generic_param_type(vm, plc, io->length, io->field_desc, io->native_aux);
                                if (vh < 0) vh = intern_class_obj(vm, cb);
                                if (vh < 0) return exec_fail_dbg(vm, __LINE__);
                            } else {
                                vh = intern_class_obj(vm, cb);
                                if (vh < 0) return exec_fail_dbg(vm, __LINE__);
                            }
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(vh);
                            break;
                        }
                        if ((strcmp(name, "getDeclaredAnnotations") == 0 || strcmp(name, "getAnnotations") == 0) && pn == 0) {
                            int ah = build_parameter_reflect_annotations(vm, io);
                            if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ah);
                            break;
                        }
                        if (strcmp(name, "isAnnotationPresent") == 0 && pn == 1) {
                            int ah = build_parameter_reflect_annotations(vm, io);
                            const char *want = "";
                            if (pargs[0].kind == VAL_REF) {
                                Obj *co = heap_get(vm, pargs[0].data);
                                if (co && co->kind == OBJ_CLASS && co->text) want = co->text;
                            }
                            int found = find_annotation_in_array(vm, ah, want);
                            if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(found >= 0);
                            break;
                        }
                        if ((strcmp(name, "getAnnotation") == 0 || strcmp(name, "getDeclaredAnnotation") == 0) && pn == 1) {
                            int ah = build_parameter_reflect_annotations(vm, io);
                            const char *want = "";
                            if (pargs[0].kind == VAL_REF) {
                                Obj *co = heap_get(vm, pargs[0].data);
                                if (co && co->kind == OBJ_CLASS && co->text) want = co->text;
                            }
                            int found = find_annotation_in_array(vm, ah, want);
                            if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = found >= 0 ? v_ref(found) : v_null();
                            break;
                        }
                        if (strcmp(name, "hashCode") == 0 && pn == 0) {
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(parameter_reflect_hash(io));
                            break;
                        }
                        if (strcmp(name, "equals") == 0 && pn == 1) {
                            int eq = 0;
                            if (pargs[0].kind == VAL_REF) {
                                Obj *oth = heap_get(vm, pargs[0].data);
                                eq = parameter_reflect_equal(vm, io, oth);
                            }
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(eq);
                            break;
                        }
                        if (strcmp(name, "toString") == 0 && pn == 0) {
                            int sh = string_alloc(vm, "parameter", 9);
                            if (sh < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(sh);
                            break;
                        }
                        Value pz; memset(&pz, 0, sizeof(pz));
                        if (rt == 'L' || rt == '[') {
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_null();
                        } else if (push_typed_result(f, rt, pz) != 0) return exec_fail_dbg(vm, __LINE__);
                        break;
                    }
                    if (io && io->kind == OBJ_ANNOTATED_TYPE &&
                        (strcmp(owner, "java/lang/reflect/AnnotatedType") == 0 ||
                         strcmp(owner, "java/lang/reflect/AnnotatedElement") == 0 ||
                         strcmp(owner, "java/lang/reflect/Type") == 0 ||
                         strcmp(owner, "java/lang/Object") == 0)) {
                        Value aargs[4]; int an = 0;
                        if (pop_method_args(f, desc, aargs, &an) != 0) return exec_fail_dbg(vm, __LINE__);
                        f->sp--; /* AnnotatedType receiver */
                        char rt = desc_ret_type(desc);
                        if ((strcmp(name, "getType") == 0 || strcmp(name, "getGenericType") == 0) && an == 0) {
                            int ch = intern_class_obj(vm, (io->elem_cls && io->elem_cls[0]) ? io->elem_cls : "java/lang/Object");
                            if (ch < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ch);
                            break;
                        }
                        if (strcmp(name, "isAnnotationPresent") == 0 && an == 1) {
                            const char *want = "";
                            if (aargs[0].kind == VAL_REF) {
                                Obj *co = heap_get(vm, aargs[0].data);
                                if (co && co->kind == OBJ_CLASS && co->text) want = co->text;
                            }
                            int found = find_annotation_in_array(vm, io->native_aux, want);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(found >= 0);
                            break;
                        }
                        if ((strcmp(name, "getDeclaredAnnotations") == 0 || strcmp(name, "getAnnotations") == 0) && an == 0) {
                            int ah = io->native_aux >= 0 ? io->native_aux : make_empty_annotation_array(vm);
                            if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ah);
                            break;
                        }
                        if ((strcmp(name, "getAnnotation") == 0 || strcmp(name, "getDeclaredAnnotation") == 0) && an == 1) {
                            const char *want = "";
                            if (aargs[0].kind == VAL_REF) {
                                Obj *co = heap_get(vm, aargs[0].data);
                                if (co && co->kind == OBJ_CLASS && co->text) want = co->text;
                            }
                            int found = find_annotation_in_array(vm, io->native_aux, want);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = found >= 0 ? v_ref(found) : v_null();
                            break;
                        }
                        if (strcmp(name, "getAnnotatedOwnerType") == 0 && an == 0) {
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_null();
                            break;
                        }
                        Value az; memset(&az, 0, sizeof(az));
                        if (rt == 'L' || rt == '[') {
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_null();
                        } else if (push_typed_result(f, rt, az) != 0) return exec_fail_dbg(vm, __LINE__);
                        break;
                    }
                    if (io && io->kind == OBJ_SYS_PROPS &&
                        (strcmp(owner, "java/util/Map") == 0)) {
                        Value args[4]; int n = 0;
                        if (pop_method_args(f, desc, args, &n) != 0) return exec_fail_dbg(vm, __LINE__);
                        f->sp--; /* props receiver */
                        if (strcmp(name, "containsKey") == 0 || strcmp(name, "contains") == 0) {
                            const char *key = n >= 1 ? value_as_string(vm, &args[0]) : NULL;
                            int has = vm_sysprop(key) != NULL;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(has);
                            break;
                        }
                        if (strcmp(name, "get") == 0 || strcmp(name, "getProperty") == 0 ||
                            strcmp(name, "getOrDefault") == 0) {
                            const char *key = n >= 1 ? value_as_string(vm, &args[0]) : NULL;
                            const char *val = vm_sysprop(key);
                            if (!val && n >= 2) {
                                if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                f->stack[f->sp++] = args[1];
                                break;
                            }
                            if (val) {
                                int sh = string_alloc(vm, val, strlen(val));
                                if (sh < 0) return exec_fail_dbg(vm, __LINE__);
                                if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                f->stack[f->sp++] = v_ref(sh);
                            } else {
                                if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                f->stack[f->sp++] = v_null();
                            }
                            break;
                        }
                        if (strcmp(name, "keySet") == 0 || strcmp(name, "entrySet") == 0 ||
                            strcmp(name, "stringPropertyNames") == 0) {
                            int eh = heap_alloc(vm, OBJ_EMPTY_SET);
                            if (eh < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(eh);
                            break;
                        }
                        if (strcmp(name, "size") == 0 || strcmp(name, "isEmpty") == 0) {
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(strcmp(name, "isEmpty") == 0 ? 0 : 1);
                            break;
                        }
                        Value z; memset(&z, 0, sizeof(z));
                        if (push_typed_result(f, desc_ret_type(desc), z) != 0) return exec_fail_dbg(vm, __LINE__);
                        break;
                    }
                    if (io && io->kind == OBJ_EMPTY_SET) {
                        Value args[4]; int n = 0;
                        if (pop_method_args(f, desc, args, &n) != 0) return exec_fail_dbg(vm, __LINE__);
                        f->sp--;
                        if (strcmp(name, "isEmpty") == 0 || strcmp(name, "contains") == 0 ||
                            strcmp(name, "containsAll") == 0 || strcmp(name, "add") == 0 ||
                            strcmp(name, "remove") == 0) {
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(strcmp(name, "isEmpty") == 0 ? 1 : 0);
                            break;
                        }
                        if (strcmp(name, "size") == 0) {
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(0);
                            break;
                        }
                        if (strcmp(name, "iterator") == 0 || strcmp(name, "spliterator") == 0) {
                            int eh = heap_alloc(vm, OBJ_EMPTY_ITERATOR);
                            if (eh < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(eh);
                            break;
                        }
                        if (strcmp(name, "stream") == 0 || strcmp(name, "parallelStream") == 0) {
                            int eh = heap_alloc(vm, OBJ_EMPTY_ITERABLE);
                            if (eh < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(eh);
                            break;
                        }
                        Value z; memset(&z, 0, sizeof(z));
                        if (push_typed_result(f, desc_ret_type(desc), z) != 0) return exec_fail_dbg(vm, __LINE__);
                        break;
                    }
                    if (io && io->kind == OBJ_ENV_MAP &&
                        (strcmp(owner, "java/util/Map") == 0)) {
                        Value args[4]; int n = 0;
                        if (pop_method_args(f, desc, args, &n) != 0) return exec_fail_dbg(vm, __LINE__);
                        f->sp--; /* map receiver */
                        char rt = desc_ret_type(desc);
                        if ((strcmp(name, "get") == 0 || strcmp(name, "containsKey") == 0 ||
                             strcmp(name, "getOrDefault") == 0) && n >= 1) {
                            const char *key = value_as_string(vm, &args[0]);
                            const char *val = key ? csg_getenv_cached(key) : NULL;
                            if (strcmp(name, "containsKey") == 0) {
                                if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                f->stack[f->sp++] = v_int(val != NULL);
                            } else if (val) {
                                int sh = string_alloc(vm, val, strlen(val));
                                if (sh < 0) return exec_fail_dbg(vm, __LINE__);
                                if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                f->stack[f->sp++] = v_ref(sh);
                            } else if (n >= 2 && strcmp(name, "getOrDefault") == 0) {
                                if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                f->stack[f->sp++] = args[1];
                            } else {
                                if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                f->stack[f->sp++] = v_null();
                            }
                            break;
                        }
                        if (strcmp(name, "keySet") == 0 || strcmp(name, "entrySet") == 0) {
                            int eh = heap_alloc(vm, OBJ_EMPTY_SET);
                            if (eh < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(eh);
                            break;
                        }
                        if (strcmp(name, "size") == 0 || strcmp(name, "isEmpty") == 0) {
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(strcmp(name, "isEmpty") == 0 ? 0 : 1);
                            break;
                        }
                        Value z; memset(&z, 0, sizeof(z));
                        if (push_typed_result(f, rt, z) != 0) return exec_fail_dbg(vm, __LINE__);
                        break;
                    }
                    if (io && io->kind == OBJ_JLA &&
                        (strcmp(owner, "jdk/internal/access/JavaLangAccess") == 0 ||
                         strcmp(owner, "jdk/internal/access/JavaLangRefAccess") == 0)) {
                        Value args[8]; int n = 0;
                        if (pop_method_args(f, desc, args, &n) != 0) return exec_fail_dbg(vm, __LINE__);
                        f->sp--; /* fake access receiver */
                        char rt = desc_ret_type(desc);
                        if (strcmp(name, "inflateBytesToChars") == 0 && n >= 5) {
                            /* jdk.internal.access.JavaLangAccess.inflateBytesToChars:
                               ISO-8859-1 等 Latin-1 解码器通过它把 byte[] 扩展为 char[]。 */
                            Obj *src = (args[0].kind == VAL_REF) ? heap_get(vm, args[0].data) : NULL;
                            Obj *dst = (args[2].kind == VAL_REF) ? heap_get(vm, args[2].data) : NULL;
                            int src_off = (int)args[1].data;
                            int dst_off = (int)args[3].data;
                            int len = (int)args[4].data;
                            if (src && dst && src->ints && dst->ints) {
                                if (src_off < 0) src_off = 0;
                                if (dst_off < 0) dst_off = 0;
                                if (len > src->length - src_off) len = src->length - src_off;
                                if (len > dst->length - dst_off) len = dst->length - dst_off;
                                for (int _i = 0; _i < len; _i++)
                                    dst->ints[dst_off + _i] = src->ints[src_off + _i] & 0xFF;
                            }
                            break;
                        }
                        if (strcmp(name, "fastUUID") == 0 && n >= 2) {
                            /* jdk.internal.access.JavaLangAccess.fastUUID(long lsb, long msb)：
                               UUID.toString() 通过它拼接 8-4-4-4-12 十六进制文本。 */
                            uint64_t lsb = (uint64_t)args[0].ldata;
                            uint64_t msb = (uint64_t)args[1].ldata;
                            char ubuf[40];
                            snprintf(ubuf, sizeof(ubuf), "%08x-%04x-%04x-%04x-%012llx",
                                     (unsigned)(msb >> 32),
                                     (unsigned)((msb >> 16) & 0xFFFFu),
                                     (unsigned)(msb & 0xFFFFu),
                                     (unsigned)((lsb >> 48) & 0xFFFFu),
                                     (unsigned long long)(lsb & 0xFFFFFFFFFFFFull));
                            int ush = string_alloc(vm, ubuf, strlen(ubuf));
                            if (ush < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ush);
                            break;
                        }
                        if (strcmp(name, "join") == 0 && n >= 5) {
                            /* JavaLangAccess.join(prefix, suffix, delimiter, String[] elts, size)：
                               StringJoiner.toString() 用它拼出最终字符串。 */
                            const char *pre = value_as_string(vm, &args[0]);
                            const char *suf = value_as_string(vm, &args[1]);
                            const char *del = value_as_string(vm, &args[2]);
                            Obj *arr = (args[3].kind == VAL_REF) ? heap_get(vm, args[3].data) : NULL;
                            int size = (int)args[4].data;
                            if (size < 0) size = 0;
                            if (arr && (arr->kind == OBJ_STRING_ARRAY || arr->kind == OBJ_REF_ARRAY) &&
                                size > arr->length)
                                size = arr->length;
                            Buffer jb;
                            buf_init(&jb);
                            if (pre) buf_bytes(&jb, (const uint8_t *)pre, strlen(pre));
                            for (int _i = 0; _i < size; _i++) {
                                if (_i > 0 && del)
                                    buf_bytes(&jb, (const uint8_t *)del, strlen(del));
                                const char *es = "null";
                                if (arr) {
                                    int _eh = arr->refs[_i];
                                    if (_eh >= 0) {
                                        Obj *_eo = heap_get(vm, _eh);
                                        const char *_t = _eo ? string_text_of(_eo) : NULL;
                                        if (!_t && _eo) _t = string_text_slow(vm, _eo);
                                        if (_t) es = _t;
                                    }
                                }
                                buf_bytes(&jb, (const uint8_t *)es, strlen(es));
                            }
                            if (suf) buf_bytes(&jb, (const uint8_t *)suf, strlen(suf));
                            int jh = heap_new_string(vm, jb.data ? (const char *)jb.data : "", jb.len);
                            buf_free(&jb);
                            if (jh < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(jh);
                            break;
                        }
                        if (rt == 'V') break;
                        if (strcmp(name, "defineClass") == 0 && (n == 5 || n == 8)) {
                            /* JavaLangAccess.defineClass：
                               5 参数：(ClassLoader, String, byte[], ProtectionDomain, String)
                               8 参数：(ClassLoader, Class, String, byte[], ProtectionDomain, boolean, int, Object)
                               供 ClassDefiner / MethodAccessorGenerator / Proxy 等动态定义字节码类。 */
                            Value cname_v = (n == 5) ? args[1] : args[2];
                            Value barr_v  = (n == 5) ? args[2] : args[3];
                            const char *cname = (cname_v.kind == VAL_REF) ? value_as_string(vm, &cname_v) : NULL;
                            Obj *barr = (barr_v.kind == VAL_REF) ? heap_get(vm, barr_v.data) : NULL;
                            int nch = -1;
                            if (barr && barr->kind == OBJ_BYTE_ARRAY && barr->ints && barr->length > 0) {
                                int blen = barr->length;
                                uint8_t *bydata = (uint8_t *)malloc((size_t)blen);
                                if (!bydata) return exec_fail_dbg(vm, __LINE__);
                                for (int bi = 0; bi < blen; bi++)
                                    bydata[bi] = (uint8_t)(barr->ints[bi] & 0xff);
                                ClassFile ncf;
                                memset(&ncf, 0, sizeof(ncf));
                                int crr = cf_read(bydata, (size_t)blen, &ncf);
                                free(bydata);
                                if (crr != 0) {
                                    if (throw_exception_at(vm, vm_alloc_exception(vm, "java/lang/ClassFormatError"), at) != 0)
                                        return exec_fail_dbg(vm, __LINE__);
                                    break;
                                }
                                char nbuf[1024];
                                nbuf[0] = 0;
                                if (cname && cname[0]) {
                                    size_t ni = 0;
                                    for (const char *q = cname; *q && ni + 1 < sizeof(nbuf); q++)
                                        nbuf[ni++] = (*q == '.') ? '/' : *q;
                                    nbuf[ni] = 0;
                                }
                                if (!nbuf[0]) {
                                    const char *cn = cf_class_name(&ncf);
                                    if (cn) snprintf(nbuf, sizeof(nbuf), "%s", cn);
                                }
                                if (!nbuf[0]) {
                                    cf_free(&ncf);
                                    return exec_fail_dbg(vm, __LINE__);
                                }
                                LoadedClass *nlc = cl_define_synthetic(vm->loader, &ncf, nbuf);
                                if (!nlc) return exec_fail_dbg(vm, __LINE__);
                                nlc->classloader_handle = (args[0].kind == VAL_REF) ? args[0].data : -1;
                                if (n == 8 && args[5].data != 0 && nlc->init_state == 0) {
                                    int ir0 = ensure_initialized(vm, nlc);
                                    if (ir0 == 2) break;
                                    if (ir0 != 0) return exec_fail_dbg(vm, __LINE__);
                                }
                                nch = intern_class_obj(vm, nbuf);
                            }
                            if (vm->frame_count == 0 || f != &vm->frames[vm->frame_count - 1]) break;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = (nch >= 0) ? v_ref(nch) : v_null();
                            break;
                        }
                        if (strcmp(name, "getEnumConstantsShared") == 0 && n >= 1) {
                            const char *raw = "";
                            if (args[0].kind == VAL_REF && args[0].data >= 0) {
                                Obj *xo = heap_at(vm, args[0].data);
                                if (xo && xo->kind == OBJ_CLASS && xo->text) raw = xo->text;
                            }
                            int ah = make_enum_constants_array(vm, raw);
                            if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ah);
                            break;
                        }
                        if (strcmp(name, "defineUnnamedModule") == 0 ||
                            strcmp(name, "addEnableNativeAccess") == 0) {
                            if (strcmp(name, "addEnableNativeAccess") == 0 && n >= 1) {
                                if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                f->stack[f->sp++] = args[0];
                                break;
                            }
                            int mh = alloc_fake_instance(vm, "java/lang/Module");
                            if (mh < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(mh);
                            break;
                        }
                        if (strcmp(name, "createOrGetClassLoaderValueMap") == 0 && n >= 1) {
                            int map_h = -1;
                            int field_si = -1;
                            Obj *clo = (args[0].kind == VAL_REF) ? heap_get(vm, args[0].data) : NULL;
                            LoadedClass *clc = vm->loader ? cl_load(vm->loader, "java/lang/ClassLoader") : NULL;
                            if (clo && clo->kind == OBJ_INSTANCE && clo->inst_class && clc) {
                                int fi = find_field_index(&clc->cf, "classLoaderValueMap");
                                if (fi >= 0) {
                                    field_si = instance_base(vm, clc) + instance_slot_index(&clc->cf, fi);
                                    if (field_si >= 0 && field_si < clo->slot_count) {
                                        ClValue *cv = &clo->slots[field_si];
                                        Obj *ex = (cv->kind == VAL_REF && cv->data >= 0) ? heap_get(vm, cv->data) : NULL;
                                        if (ex && ex->kind == OBJ_INSTANCE && ex->inst_class &&
                                            strcmp(ex->inst_class->name, "java/util/concurrent/ConcurrentHashMap") == 0)
                                            map_h = cv->data;
                                    }
                                }
                            }
                            if (map_h < 0) {
                                LoadedClass *mcl = vm->loader ? cl_load(vm->loader, "java/util/concurrent/ConcurrentHashMap") : NULL;
                                int mi = mcl ? find_ctor_method_index(mcl, "()V") : -1;
                                int ir = create_and_invoke_ctor(vm, mcl, mi, NULL, 0, &map_h);
                                if (ir == 2) break;
                                if (ir != 0 || map_h < 0) return exec_fail_dbg(vm, __LINE__);
                                if (clo && field_si >= 0 && field_si < clo->slot_count) {
                                    clo->slots[field_si].kind = VAL_REF;
                                    clo->slots[field_si].data = map_h;
                                }
                            }
                            if (vm->frame_count == 0 || f != &vm->frames[vm->frame_count - 1]) break;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(map_h);
                            break;
                        }
                        Value z; memset(&z, 0, sizeof(z));
                        if (push_typed_result(f, rt, z) != 0) return exec_fail_dbg(vm, __LINE__);
                        break;
                    }
                    if (io && io->kind == OBJ_URL_ENUM &&
                        strcmp(owner, "java/util/Enumeration") == 0) {
                        if (strcmp(name, "hasMoreElements") == 0 && argc == 0) {
                            f->sp--;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(io->native_aux < io->length);
                            break;
                        }
                        if (strcmp(name, "nextElement") == 0 && argc == 0) {
                            f->sp--;
                            if (io->native_aux >= io->length) {
                                if (throw_exception_at(vm, vm_alloc_exception(
                                        vm, "java/util/NoSuchElementException"), at) != 0) return exec_fail_dbg(vm, __LINE__);
                                break;
                            }
                            int _uh = io->refs[io->native_aux++];
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(_uh);
                            break;
                        }
                    }
                    if (io && io->kind == OBJ_DIR_STREAM &&
                        (strcmp(owner, "java/nio/file/DirectoryStream") == 0 ||
                         strcmp(owner, "java/lang/Iterable") == 0 ||
                         strcmp(owner, "java/util/Iterator") == 0 ||
                         strcmp(owner, "java/io/Closeable") == 0 ||
                         strcmp(owner, "java/lang/AutoCloseable") == 0)) {
                        if (strcmp(name, "iterator") == 0 && argc == 0) {
                            /* 目录流自身充当 Iterator：游标归零后返回同一个对象 */
                            io->native_aux = 0;
                            f->sp--;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(irecv.data);
                            break;
                        }
                        if (strcmp(name, "close") == 0 && argc == 0) {
                            f->sp--;
                            break;
                        }
                        if (strcmp(name, "hasNext") == 0 && argc == 0) {
                            f->sp--;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(io->native_aux < io->length);
                            break;
                        }
                        if (strcmp(name, "next") == 0 && argc == 0) {
                            f->sp--;
                            if (io->native_aux >= io->length) {
                                if (throw_exception_at(vm, vm_alloc_exception(
                                        vm, "java/util/NoSuchElementException"), at) != 0) return exec_fail_dbg(vm, __LINE__);
                                break;
                            }
                            int _dh = io->refs[io->native_aux++];
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(_dh);
                            break;
                        }
                        if (strcmp(name, "remove") == 0 && argc == 0) {
                            f->sp--;
                            break;
                        }
                    }
                    if (io && io->kind == OBJ_EMPTY_ENUMERATION &&
                        strcmp(owner, "java/util/Enumeration") == 0) {
                        if (strcmp(name, "hasMoreElements") == 0 && argc == 0) {
                            f->sp--;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(0);
                            break;
                        }
                        if (strcmp(name, "nextElement") == 0 && argc == 0) {
                            if (throw_exception_at(vm, vm_alloc_exception(
                                    vm, "java/util/NoSuchElementException"), at) != 0) return exec_fail_dbg(vm, __LINE__);
                            break;
                        }
                    }
                    if (io && io->kind == OBJ_EMPTY_ITERATOR &&
                        strcmp(owner, "java/util/Iterator") == 0) {
                        if (strcmp(name, "hasNext") == 0 && argc == 0) {
                            f->sp--;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(0);
                            break;
                        }
                        if (strcmp(name, "next") == 0 && argc == 0) {
                            if (throw_exception_at(vm, vm_alloc_exception(
                                    vm, "java/util/NoSuchElementException"), at) != 0) return exec_fail_dbg(vm, __LINE__);
                            break;
                        }
                        if (strcmp(name, "remove") == 0 && argc == 0) {
                            f->sp--;
                            break;
                        }
                    }
                }
                if (strncmp(owner, "org/apache/juli/logging/", 24) == 0) {
                    if (strncmp(name, "is", 2) == 0 && strstr(name, "Enabled")) {
                        f->sp -= desc_arg_slots(desc) + 1;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_int(0);
                        break;
                    }
                    if (strcmp(name, "info") == 0 || strcmp(name, "warn") == 0 || strcmp(name, "error") == 0 ||
                        strcmp(name, "debug") == 0 || strcmp(name, "trace") == 0 || strcmp(name, "fatal") == 0) {
                        f->sp -= desc_arg_slots(desc) + 1;
                        break;
                    }
                }
                if (strcmp(name, "getClass") == 0 && argc == 0 && irecv.kind == VAL_REF) {
                    Obj *o = heap_get(vm, irecv.data);
                    const char *tn = NULL; char abuf[256];
                    if (o) {
                        if (o->kind == OBJ_INSTANCE && o->inst_class) tn = o->inst_class->name;
                        else if (o->kind == OBJ_STRING) tn = "java/lang/String";
                        else if (o->kind == OBJ_CLASS) tn = "java/lang/Class";
                        else if (obj_is_prim_array(o->kind) || obj_is_ref_array(o->kind)) tn = obj_array_binary_name(o, abuf, sizeof(abuf));
                        else if (o->kind == OBJ_ANNOTATION) tn = o->elem_cls ? o->elem_cls : "java/lang/annotation/Annotation";
                        else if (o->kind == OBJ_PROXY) tn = o->text ? o->text : "jdk/proxy1/$Proxy";
                    }
                    if (tn) {
                        int ch = (o && o->kind == OBJ_PROXY) ? proxy_class_handle(vm, o)
                                                              : intern_class_obj(vm, tn);
                        f->sp--;
                        if (ch < 0) return exec_fail_dbg(vm, __LINE__);
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_ref(ch);
                        break;
                    }
                }
                /* 1) 链接期解析：从点名的接口出发（含父接口）。 */
iface_generic_resolve:
                /* 同 invokevirtual：完整特判链未命中后，记住该 state=2 接口调用点
                   的接收者实际类，后续直接进入通用链接解析。 */
                if (!vm->trace && _mres && _mres->state == 2 && _mres->kind == 3 &&
                    irecv.kind == VAL_REF) {
                    Obj *_isrecv = heap_get(vm, irecv.data);
                    int _igen_ok = (_mres->fast_tag != 0) ||
                        (_mres->fast_tag == 0 && _mres->pad1 == 0) ||
                        (owner && (strncmp(owner, "java/", 5) == 0 ||
                                   strncmp(owner, "jdk/", 4) == 0 ||
                                   strncmp(owner, "javax/", 6) == 0 ||
                                   strncmp(owner, "sun/", 4) == 0));
                    if (_igen_ok && _isrecv && _isrecv->kind == OBJ_INSTANCE && !_isrecv->is_fake &&
                        _isrecv->inst_class) {
                        _mres->ic_generic_recv = _isrecv->inst_class;
                        _mres->ic_generic_ready = 1;
                    }
                }
                int _iface_link_cached =
                    (_mres && _mres->state == 2 && _mres->kind == 3 &&
                     _mres->lc && _mres->decl && _mres->m);
                LoadedClass *iface = _iface_link_cached
                    ? _mres->lc : cl_load(vm->loader, owner);
                if (!iface) return exec_fail_dbg(vm, __LINE__);
                LoadedClass *link_owner = NULL;
                const MethodInfo *resolved = NULL;
                if (_iface_link_cached) {
                    link_owner = _mres->decl;
                    resolved = _mres->m;
                } else {
                    link_owner = iface_resolve(vm, iface, name, desc, &resolved);
                    if (!link_owner) {
                        LoadedClass *objlc = cl_load(vm->loader, "java/lang/Object");
                        const MethodInfo *om = objlc ? cf_find_method(&objlc->cf, name, desc) : NULL;
                        if (om) {
                            link_owner = objlc;
                            resolved = om;
                        }
                    }
                }
                if (!resolved || !link_owner) {
                    fprintf(stderr, "csgv: unknown interface method %s.%s\n",
                            owner, name);
                    return exec_fail_dbg(vm, __LINE__);
                }
                if (resolved->access_flags & ACC_STATIC) {
                    fprintf(stderr, "csgv: invokeinterface on static method %s.%s\n",
                            owner, name);
                    return exec_fail_dbg(vm, __LINE__);
                }
                if (_mres && _mres->state == 2 && _mres->kind == 3) {
                    _mres->lc = iface;
                    _mres->decl = link_owner;
                    _mres->m = resolved;
                }
                /* 2) 运行期选择：接收者的实际类（含接口默认方法） */
                Value recv = f->stack[f->sp - 1 - argc];
                if (recv.kind == VAL_NULL) {
                    if (throw_null_pointer(vm, at) != 0) return exec_fail_dbg(vm, __LINE__);
                    break;
                }
                Obj *inst = instance_of(vm, &recv, "invokeinterface");
                if (!inst || !inst->inst_class) {
                    if (getenv("CSG_DEBUG_STREAM") && strstr(owner, "stream/")) {
                        Obj *dbg_recv = (recv.kind == VAL_REF) ? heap_get(vm, recv.data) : NULL;
                        fprintf(stderr, "[stream-badrecv] %s.%s%s recv.kind=%d data=%lld obj=%p okind=%d elem=%s text=%s len=%d sp=%d argc=%d\n",
                                owner, name, desc, (int)recv.kind, (long long)recv.data, (void*)dbg_recv,
                                dbg_recv ? (int)dbg_recv->kind : -1,
                                (dbg_recv && dbg_recv->elem_cls) ? dbg_recv->elem_cls : "-",
                                (dbg_recv && dbg_recv->text) ? dbg_recv->text : "-",
                                dbg_recv ? dbg_recv->length : -1, f->sp, argc);
                        for (int si = f->sp - 1; si >= 0 && si >= f->sp - 6; si--) {
                            Obj *so = (f->stack[si].kind == VAL_REF) ? heap_get(vm, f->stack[si].data) : NULL;
                            fprintf(stderr, "  stack[%d] vk=%d data=%lld ok=%d elem=%s text=%s\n", si,
                                    (int)f->stack[si].kind, (long long)f->stack[si].data,
                                    so ? (int)so->kind : -1,
                                    (so && so->elem_cls) ? so->elem_cls : "-",
                                    (so && so->text) ? so->text : "-");
                        }
                    }
                    fprintf(stderr, "  invokeinterface %s.%s%s pc=%u\n", owner, name, desc, at);
                    for (int di = vm->frame_count - 1; di >= 0 && di >= vm->frame_count - 8; di--) {
                        Frame *df = &vm->frames[di];
                        const char *dcn = (df->owner && df->owner->name) ? df->owner->name : "?";
                        const char *dmn = (df->method && df->clazz) ? cf_utf8(df->clazz, df->method->name_index) : "?";
                        fprintf(stderr, "    #%s.%s pc=%u\n", dcn, dmn ? dmn : "?", df->pc);
                    }
                    return exec_fail_dbg(vm, __LINE__);
                }
                if (!class_is_subtype(vm, inst->inst_class, iface)) {
                    fprintf(stderr,
                            "csgv: invokeinterface receiver is not a %s (it is %s)\n",
                            owner, inst->inst_class->name);
                    return exec_fail_dbg(vm, __LINE__);
                }
                const MethodInfo *callee = NULL;
                LoadedClass *decl = NULL;
                if (select_impl_cached(vm, inst->inst_class, name, desc, &decl, &callee) != 1 ||
                    !callee ||
                    ((callee->access_flags & ACC_ABSTRACT) && inst->inst_class->name &&
                     strcmp(inst->inst_class->name, "java/nio/channels/SocketChannel") == 0)) {
                    /* VM 轻量 NIO 通道（抽象 SocketChannel/ServerSocketChannel 的假实例）没有 JDK 实现，
                     * Netty 经 NetworkChannel 查询/设置 SocketOption：声明不支持任何选项。 */
                    if (inst->inst_class->name &&
                        (strcmp(inst->inst_class->name, "java/nio/channels/SocketChannel") == 0 ||
                         strcmp(inst->inst_class->name, "java/nio/channels/ServerSocketChannel") == 0) &&
                        strcmp(owner, "java/nio/channels/NetworkChannel") == 0) {
                        if (strcmp(name, "supportedOptions") == 0 && argc == 0) {
                            LoadedClass *hs_lc = cl_load(vm->loader, "java/util/HashSet");
                            const MethodInfo *hs_ctor = NULL;
                            if (hs_lc) {
                                for (uint16_t hi = 0; hi < hs_lc->cf.methods_count; hi++) {
                                    const char *hn = cf_utf8(&hs_lc->cf, hs_lc->cf.methods[hi].name_index);
                                    const char *hd = cf_utf8(&hs_lc->cf, hs_lc->cf.methods[hi].desc_index);
                                    if (hn && hd && strcmp(hn, "<init>") == 0 && strcmp(hd, "()V") == 0) {
                                        hs_ctor = &hs_lc->cf.methods[hi];
                                        break;
                                    }
                                }
                            }
                            if (!hs_lc || !hs_ctor) return exec_fail_dbg(vm, __LINE__);
                            int eir_h = ensure_initialized(vm, hs_lc);
                            if (eir_h == 2) break;
                            if (eir_h != 0) return exec_fail_dbg(vm, __LINE__);
                            int hs_h = heap_alloc(vm, OBJ_INSTANCE);
                            if (hs_h < 0) return exec_fail_dbg(vm, __LINE__);
                            Obj *hs_o = heap_at(vm, hs_h);
                            hs_o->inst_class = hs_lc;
                            if (init_instance_slots(vm, hs_o, hs_lc) != 0) return exec_fail_dbg(vm, __LINE__);
                            f->sp -= argc + 1;
                            int hir = invoke_ctor_sync(vm, hs_lc, hs_ctor, hs_h, NULL, 0);
                            if (hir == 2) break;
                            if (hir != 0) return hir;
                            if (vm->frame_count == 0 || f != &vm->frames[vm->frame_count - 1]) break;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(hs_h);
                            break;
                        }
                        if (strcmp(name, "setOption") == 0 && argc == 2) {
                            f->sp -= 3;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = recv;
                            break;
                        }
                        if (strcmp(name, "getOption") == 0 && argc == 1) {
                            f->sp -= 2;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_null();
                            break;
                        }
                    }
                    /* 经 Readable/Scattering/Writable/GatheringByteChannel 接口读写假通道：
                     * 与 SocketChannel.read/write 的 invokevirtual 拦截共用同一原生实现。 */
                    if (nio_real_enabled() && inst->inst_class->name &&
                        (strcmp(inst->inst_class->name, "java/nio/channels/SocketChannel") == 0) &&
                        (strcmp(owner, "java/nio/channels/ReadableByteChannel") == 0 ||
                         strcmp(owner, "java/nio/channels/ScatteringByteChannel") == 0 ||
                         strcmp(owner, "java/nio/channels/WritableByteChannel") == 0 ||
                         strcmp(owner, "java/nio/channels/GatheringByteChannel") == 0 ||
                         strcmp(owner, "java/nio/channels/ByteChannel") == 0)) {
                        int is_rd = strcmp(name, "read") == 0, is_wr = strcmp(name, "write") == 0;
                        int ch_h = (recv.kind == VAL_REF) ? recv.data : -1;
                        if ((is_rd || is_wr) && argc == 1 && strcmp(desc, "(Ljava/nio/ByteBuffer;)I") == 0) {
                            Value bv = f->stack[f->sp - 1];
                            int bh = (bv.kind == VAL_REF) ? bv.data : -1;
                            int r = is_rd ? nio_socket_read_bb(vm, ch_h, bh) : nio_socket_write_bb(vm, ch_h, bh);
                            f->sp -= 2;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(r);
                            break;
                        }
                        if ((is_rd || is_wr) && (argc == 1 || argc == 3) &&
                            (strcmp(desc, "([Ljava/nio/ByteBuffer;)J") == 0 ||
                             strcmp(desc, "([Ljava/nio/ByteBuffer;II)J") == 0)) {
                            Value av = f->stack[f->sp - argc];
                            int ah = (av.kind == VAL_REF) ? av.data : -1;
                            int st = (argc == 3) ? (int)f->stack[f->sp - 2].data : 0;
                            int ln = (argc == 3) ? (int)f->stack[f->sp - 1].data : -1;
                            long long r = is_rd ? nio_socket_read_bb_array(vm, ch_h, ah, st, ln)
                                                : nio_socket_write_bb_array(vm, ch_h, ah, st, ln);
                            f->sp -= argc + 1;
                            if (push_long(f, r) != 0) return exec_fail_dbg(vm, __LINE__);
                            break;
                        }
                    }
                    fprintf(stderr, "csgv: abstract method %s.%s\n", owner, name);
                    return exec_fail_dbg(vm, __LINE__);
                }
                if (_mres) {
                    if (_mres->state == 0) {
                        _mres->kind = 3;
                        _mres->argc = argc;
                        _mres->is_static = 0;
                        _mres->name = name;
                        _mres->desc = desc;
                        _mres->owner = owner;
                        _mres->lc = iface;
                        if (!inst->is_fake && !iface_special_call(owner)) {
                            _mres->decl = decl;
                            _mres->m = callee;
                            _mres->ic_recv = inst->inst_class;
                            _mres->ic_decl = decl;
                            _mres->ic_m = callee;
                            _mres->state = 1;
                        } else {
                            _mres->decl = link_owner;
                            _mres->m = resolved;
                            _mres->state = 2;
                        }
                    } else if (_mres->state == 1 && !inst->is_fake) {
                        cp_pic_record(_mres, inst->inst_class, decl, callee);
                    }
                }
                if (_mres && _mres->state == 2 && _mres->kind == 3 &&
                    !inst->is_fake && inst->inst_class) {
                    int _igen_ok = (_mres->fast_tag != 0) ||
                        (_mres->fast_tag == 0 && _mres->pad1 == 0) ||
                        (owner && (strncmp(owner, "java/", 5) == 0 ||
                                   strncmp(owner, "jdk/", 4) == 0 ||
                                   strncmp(owner, "javax/", 6) == 0 ||
                                   strncmp(owner, "sun/", 4) == 0));
                    if (_igen_ok) {
                        _mres->ic_generic_recv = inst->inst_class;
                        _mres->ic_generic_ready = 1;
                    }
                }
                /* 类的 native 实现经接口引用调用（I i = new C(); i.m()）：
                   接口方法本身不能是 native（JLS 9.4），但实现类的方法可以是，
                   选中后与 invokevirtual 走同一个原生分派。 */
                if (callee->access_flags & ACC_NATIVE) {
                    if (native_invoke(vm, f, decl, callee, argc, 1, at) != 0) return exec_fail_dbg(vm, __LINE__);
                    break;
                }
                if ((callee->access_flags & ACC_ABSTRACT) || !callee->code) {
                    fprintf(stderr, "csgv: abstract method %s.%s\n", owner, name);
                    return exec_fail_dbg(vm, __LINE__);
                }
                if (vm->frame_count >= FRAME_CAP) {
                    fprintf(stderr, "csgv: call stack overflow\n");
                    return exec_fail_dbg(vm, __LINE__);
                }
                Frame nf;
                if (frame_begin_call(vm, &nf, callee, decl, f, argc, 1, at) != 0) return exec_fail_dbg(vm, __LINE__);
                if (frame_enter_sync(vm, &nf) != 0) {
                    frame_release(&nf);
                    return exec_fail_dbg(vm, __LINE__);
                }
                vm->frames[vm->frame_count++] = nf;
                break;
    } while (0);
    return 0;
}
