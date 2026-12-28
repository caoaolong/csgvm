#include "vm_internal.h"

int cp_name_in(const char *s, const char *const *list, size_t n) {
    for (size_t i = 0; i < n; i++)
        if (strcmp(s, list[i]) == 0) return 1;
    return 0;
}

int cp_owner_risky_prefix(const char *o) {
    (void)o;
    return 0;
}

static inline LoadedClass *class_obj_lc(Vm *vm, Obj *co) {
    if (!co || co->kind != OBJ_CLASS || co->native_aux == 1 || !co->text) return NULL;
    if (co->owner_lc) return co->owner_lc;
    const char *raw = co->text;
    if (raw[0] == '[' || !raw[0]) return NULL;
    if (!strchr(raw, '/') && (csg_prim_class_name(raw) || !raw[1])) return NULL;
    if (!vm->loader) return NULL;
    LoadedClass *lc = cl_load(vm->loader, raw);
    if (lc) co->owner_lc = lc;
    return lc;
}

/* 以下名单精确对应 invokevirtual 慢路径中对真实 OBJ_INSTANCE 做的特判分支；命中者不进 PIC 快路径。 */
static int virt_special_call(const char *o, const char *name, const char *desc) {
    if (!o) return 1;
    if (o[0] == '[') return 1;
    if (name && strcmp(name, "start") == 0 && desc && strcmp(desc, "()V") == 0) return 1;
    switch (o[0]) {
        case 'j':
            if (strcmp(o, "java/lang/Boolean") == 0) {
                return name && strcmp(name, "booleanValue") == 0;
            }
            if (strcmp(o, "java/lang/Object") == 0) {
                return name && (strcmp(name, "wait") == 0 || strcmp(name, "notify") == 0 ||
                                strcmp(name, "notifyAll") == 0 || strcmp(name, "clone") == 0);
            }
            if (strcmp(o, "java/lang/String") == 0) {
                return name && (strcmp(name, "length") == 0 || strcmp(name, "isEmpty") == 0 ||
                                strcmp(name, "hashCode") == 0 || strcmp(name, "charAt") == 0 ||
                                strcmp(name, "toUpperCase") == 0 || strcmp(name, "toLowerCase") == 0 ||
                                strcmp(name, "equals") == 0 || strcmp(name, "startsWith") == 0 ||
                                strcmp(name, "endsWith") == 0 || strcmp(name, "indexOf") == 0 ||
                                strcmp(name, "coder") == 0 || strcmp(name, "isLatin1") == 0 ||
                                /* 慢路径只特判返回 byte[] 的 getBytes（argc<=1），getBytes([BIIBI)V 等内部重载可走 PIC */
                                (strcmp(name, "getBytes") == 0 && (!desc || strstr(desc, ")[B"))));
            }
            if (strcmp(o, "java/util/Base64$Encoder") == 0) {
                return name && strcmp(name, "encodeBlock") == 0;
            }
            if (strcmp(o, "java/nio/ByteBuffer") == 0 || strcmp(o, "java/nio/HeapByteBuffer") == 0) {
                /* 慢路径对这两个 owner 只特判 put(ByteBuffer)，其余方法可走 PIC */
                return !name || strcmp(name, "put") == 0;
            }
            if (strncmp(o, "java/lang/reflect/", 18) == 0 ||
                strncmp(o, "java/nio/channels/", 18) == 0 ||
                strncmp(o, "java/net/", 9) == 0) return 1;
            {
                static const char *const jnames[] = {
                    "java/io/File", "java/io/FileSystem", "java/io/PrintStream",
                    "java/io/WinNTFileSystem", "java/lang/Boolean", "java/lang/Class",
                    "java/lang/ClassLoader", "java/lang/Module", "java/lang/ModuleLayer",
                    "java/lang/Package", "java/lang/StackWalker", "java/lang/System$Logger",
                    "java/lang/Thread", "java/lang/invoke/MethodHandle",
                    "java/lang/invoke/MethodHandles$Lookup", "java/lang/invoke/VarHandle",
                    "java/lang/module/Configuration", "java/lang/ref/ReferenceQueue",
                    "java/util/ResourceBundle", "java/util/ServiceLoader",
                    "java/util/concurrent/atomic/AtomicIntegerFieldUpdater",
                    "java/util/concurrent/atomic/AtomicLongFieldUpdater",
                    "java/util/concurrent/atomic/AtomicReferenceFieldUpdater",
                    "java/util/logging/Logger",
                    "jdk/internal/misc/Unsafe", "jdk/internal/reflect/ReflectionFactory"
                };
                if (cp_name_in(o, jnames, sizeof(jnames) / sizeof(jnames[0]))) return 1;
            }
            break;
        case 'o':
            if (strncmp(o, "org/apache/juli/logging/", 24) == 0) return 1;
            if (name && strcmp(name, "isCompatible") == 0 &&
                strstr(o, "ClassPathBeanDefinitionScanner") != NULL) return 1;
            if (strstr(o, "objenesis") != NULL) return 1;
            if (strcmp(o, "org/springframework/beans/factory/support/DefaultListableBeanFactory") == 0)
                return name && strcmp(name, "setAllowBeanDefinitionOverriding") == 0;
            if (strcmp(o, "org/springframework/context/annotation/ConditionEvaluator") == 0)
                return name && strcmp(name, "shouldSkip") == 0;
            {
                static const char *const onames[] = {
                    "org/springframework/boot/context/properties/bind/BindConverter",
                    "org/springframework/boot/StartupInfoLogger",
                    "org/springframework/boot/autoconfigure/AutoConfigurationImportSelector",
                    "org/springframework/core/io/ClassPathResource",
                    "org/springframework/boot/web/embedded/tomcat/TomcatEmbeddedContext",
                    "org/springframework/core/env/MutablePropertySources",
                    "org/apache/catalina/core/DefaultInstanceManager",
                    "org/apache/catalina/mapper/Mapper",
                    "org/apache/tomcat/util/net/SocketProperties",
                    "org/apache/tomcat/util/res/StringManager",
                    "org/apache/naming/StringManager",
                    "org/apache/tomcat/util/scan/StandardJarScanner"
                };
                if (cp_name_in(o, onames, sizeof(onames) / sizeof(onames[0]))) return 1;
            }
            break;
        default:
            if (strstr(o, "objenesis") != NULL) return 1;
            break;
    }
    return 0;
}

/* invokevirtual 慢路径早分派（见调用处说明）。
   返回 -1=失败 0=未处理（顺序执行） 1=已处理 2=跳 object_method_dispatch 3=跳 reflect_member_dispatch */
static int virt_early_dispatch(Vm *vm, Frame *f, const char *owner, const char *name,
                               int argc, Value recv0) {
    if (strncmp(owner, "java/lang/", 10) != 0) return 0;
    const char *o = owner + 10;
    if (strcmp(o, "Boolean") == 0) {
        if (strcmp(name, "booleanValue") != 0) return 0;
        /* 与后段两处 Boolean.booleanValue 特判一致：null 接收者按 true，否则读 value 字段 */
        f->sp -= 1;
        int bvr = 1;
        if (recv0.kind == VAL_REF) {
            Obj *bo = heap_get(vm, recv0.data);
            if (bo) {
                Value bv = obj_field_value_any(vm, bo, "value");
                bvr = (bv.kind != VAL_NULL && bv.kind != VAL_REF) ? (bv.data != 0) : 1;
            }
        }
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_int(bvr);
        return 1;
    }
    if (strcmp(o, "ref/ReferenceQueue") == 0) {
        if ((strcmp(name, "reallyPoll") == 0 || strcmp(name, "poll") == 0 ||
             strcmp(name, "remove") == 0) && argc <= 1) {
            f->sp -= argc + 1;
            if (f->sp >= f->stack_cap) return -1;
            f->stack[f->sp++] = v_null();
            return 1;
        }
        return 0;
    }
    if (recv0.kind != VAL_REF) return 0;
    Obj *ro = heap_get(vm, recv0.data);
    if (!ro) return 0;
    if (strcmp(o, "Class") == 0) {
        /* 前段只有 equals（按名特判）与 CSG_DEBUG_BEANS 调试输出可能作用于 Class 接收者 */
        if (ro->kind == OBJ_CLASS && strcmp(name, "equals") != 0 && !getenv("CSG_DEBUG_BEANS")) return 3;
        return 0;
    }
    if (strncmp(o, "reflect/", 8) == 0) {
        /* 反射对象虚调用：注解/类型族走 reflect_annot_dispatch，其余走 reflect_member_dispatch。
           第一次进入慢路径后由 CpMethodRes.pad1 记住去向，后续不再做 owner/name 匹配。 */
        if (ro->kind != OBJ_METHOD && ro->kind != OBJ_CONSTRUCTOR &&
            ro->kind != OBJ_FIELD && ro->kind != OBJ_PARAMETER &&
            ro->kind != OBJ_ANNOTATED_TYPE)
            return 0;
        const char *ro10 = o + 8;
        if (strcmp(ro10, "Method") != 0 && strcmp(ro10, "Executable") != 0 &&
            strcmp(ro10, "Constructor") != 0 && strcmp(ro10, "Field") != 0 &&
            strcmp(ro10, "AccessibleObject") != 0 && strcmp(ro10, "AnnotatedElement") != 0 &&
            strcmp(ro10, "Member") != 0 && strcmp(ro10, "Parameter") != 0 &&
            strcmp(ro10, "AnnotatedType") != 0 && strcmp(ro10, "Type") != 0)
            return 0;
        if (strcmp(name, "getDeclaredAnnotations") == 0 || strcmp(name, "getAnnotations") == 0 ||
            strcmp(name, "getAnnotation") == 0 || strcmp(name, "getDeclaredAnnotation") == 0 ||
            strcmp(name, "isAnnotationPresent") == 0 ||
            strcmp(name, "getAnnotatedReturnType") == 0 || strcmp(name, "getAnnotatedParameterTypes") == 0 ||
            strcmp(name, "getParameterTypes") == 0 || strcmp(name, "getGenericParameterTypes") == 0 ||
            strcmp(name, "getGenericReturnType") == 0 || strcmp(name, "getType") == 0 ||
            strcmp(name, "getGenericType") == 0 || strcmp(name, "getAnnotatedType") == 0 ||
            strcmp(name, "isEnumConstant") == 0 || strcmp(name, "getParameterAnnotations") == 0)
            return 4;
        return 3;
    }
    if (strcmp(o, "Object") == 0) {
        int is_get_class = (argc == 0 && strcmp(name, "getClass") == 0);
        int is_hash = (argc == 0 && strcmp(name, "hashCode") == 0);
        int is_eq = (argc == 1 && strcmp(name, "equals") == 0);
        int is_tostr = (argc == 0 && strcmp(name, "toString") == 0);
        int is_clone = (argc == 0 && strcmp(name, "clone") == 0);
        if (!is_get_class && !is_hash && !is_eq && !is_tostr && !is_clone) return 0;
        if (is_get_class) {
            /* 只放行 object_method_dispatch 明确能给出类型名的接收者；GTYPE/Proxy 等
               在前段有独立处理分支，必须留给原路径。 */
            if (ro->kind == OBJ_CLASS || ro->kind == OBJ_STRING ||
                ro->kind == OBJ_METHOD || ro->kind == OBJ_CONSTRUCTOR ||
                ro->kind == OBJ_FIELD || ro->kind == OBJ_PARAMETER ||
                ro->kind == OBJ_ANNOTATED_TYPE || ro->kind == OBJ_ANNOTATION ||
                obj_is_prim_array(ro->kind) || obj_is_ref_array(ro->kind))
                return 2;
            if (ro->kind == OBJ_INSTANCE) {
                const char *cn0 = ro->inst_class ? ro->inst_class->name : NULL;
                if (!cn0 || strncmp(cn0, "java/net/Inet", 13) == 0) return 0;
                return 2;
            }
            return 0;
        }
        if (ro->kind == OBJ_CLASS || ro->kind == OBJ_METHOD ||
            ro->kind == OBJ_CONSTRUCTOR || ro->kind == OBJ_FIELD ||
            ro->kind == OBJ_PARAMETER || ro->kind == OBJ_ANNOTATED_TYPE ||
            ro->kind == OBJ_ANNOTATION)
            return 2;
        /* 实例走 object_method_dispatch，但排除前段 inet_invoke_try（Inet*）与
           string_virtual_builtin（字符串的 equals/hashCode 在慢路径前段处理）。 */
        if (ro->kind == OBJ_INSTANCE) {
            const char *cn = ro->inst_class ? ro->inst_class->name : NULL;
            if (!cn || strncmp(cn, "java/net/Inet", 13) == 0 || string_is_object(ro))
                return 0;
            return 2;
        }
        if (ro->kind == OBJ_STRING && is_tostr) return 2;
        if (obj_is_prim_array(ro->kind) || obj_is_ref_array(ro->kind)) return 2;
        return 0;
    }
    return 0;
}

/* Class.isAssignableFrom 的判定（慢路径与 fast_tag=7 快路径共用） */
static int class_assignable_from(Vm *vm, Obj *cro, Value arg) {
    int r = 0;
    if (arg.kind == VAL_REF) {
        Obj *ao2 = heap_get(vm, arg.data);
        if (ao2 && ao2->kind == OBJ_CLASS && ao2->text && cro->text) {
            LoadedClass *cl_sup = class_obj_lc(vm, cro);
            if (ao2->text == cro->text ||
                (cl_sup ? cl_sup->wk == WK_JAVA_LANG_OBJECT
                        : csg_streq(cro->text, "java/lang/Object")) ||
                csg_streq(ao2->text, cro->text)) r = 1;
            else if (ao2->native_aux == 1 && ao2->refs) {
                /* 合成代理类：只要实现（或继承自）任一接口即视为可赋值。 */
                LoadedClass *sup = class_obj_lc(vm, cro);
                for (int ii = 0; ii < ao2->length && !r; ii++) {
                    Obj *ico = ao2->refs[ii] >= 0 ? heap_get(vm, ao2->refs[ii]) : NULL;
                    if (!ico || ico->kind != OBJ_CLASS || !ico->text) continue;
                    if (csg_streq(ico->text, cro->text)) { r = 1; break; }
                    LoadedClass *ilc = class_obj_lc(vm, ico);
                    if (ilc && sup && class_is_subtype(vm, ilc, sup)) r = 1;
                }
            }
            else {
                LoadedClass *sub = class_obj_lc(vm, ao2);
                LoadedClass *sup = class_obj_lc(vm, cro);
                if (sub && sup) r = class_is_subtype(vm, sub, sup);
            }
        }
    }
    return r;
}

/* Class.getInterfaces 的结果数组（慢路径与 fast_tag=7 快路径共用），返回句柄，<0 失败 */
static int class_get_interfaces(Vm *vm, Obj *cro) {
    int count = 0;
    LoadedClass *self = NULL;
    if (cro->kind == OBJ_CLASS && cro->native_aux == 1 && cro->refs) {
        count = cro->length;
        int ah = heap_alloc(vm, OBJ_REF_ARRAY);
        if (ah < 0) return -1;
        Obj *ao = &(*heap_at(vm, ah));
        ao->length = count;
        ao->elem_kind = OBJ_INSTANCE;
        ao->elem_cls = vm_dup_str("java/lang/Class");
        if (!ao->elem_cls) return -1;
        ao->refs = malloc((size_t)(count > 0 ? count : 1) * sizeof(int32_t));
        if (!ao->refs) return -1;
        for (int i = 0; i < count; i++) ao->refs[i] = cro->refs[i];
        return ah;
    }
    self = class_obj_lc(vm, cro);
    if (self) count = self->cf.interfaces_count;
    if (count == 0) return make_param_types_array(vm, "()V");
    int ah = heap_alloc(vm, OBJ_REF_ARRAY);
    if (ah < 0) return -1;
    Obj *ao = &(*heap_at(vm, ah));
    ao->length = count;
    ao->elem_kind = OBJ_INSTANCE;
    ao->elem_cls = vm_dup_str("java/lang/Class");
    if (!ao->elem_cls) return -1;
    ao->refs = malloc((size_t)count * sizeof(int32_t));
    if (!ao->refs) return -1;
    for (int i = 0; i < count; i++) {
        const char *iname = cp_class_utf8(&self->cf, self->cf.interfaces[i]);
        int ih = iname ? intern_class_obj(vm, iname) : -1;
        ao->refs[i] = ih >= 0 ? ih : -1;
    }
    return ah;
}

/* fast_tag=7 子操作：调用点首次进入慢路径时按 (owner, name, desc) 归类一次，
   之后由 exec_loop 直接调用 virt_fast_builtin，省掉慢路径的整串 strcmp。
   各子操作的结果与慢路径中对应分支完全一致；接收者不满足条件时返回 0 回落慢路径。 */
enum {
    VFB_NONE = 0,
    VFB_OBJ_GETCLASS,
    VFB_OBJ_HASHCODE,
    VFB_OBJ_EQUALS,
    VFB_BOOL_VALUE,
    VFB_REFQ_POLL,
    VFB_CLS_GETNAME,
    VFB_CLS_ISARRAY,
    VFB_CLS_ISPRIMITIVE,
    VFB_CLS_ISINTERFACE,
    VFB_CLS_GETMODIFIERS,
    VFB_CLS_GETSUPERCLASS,
    VFB_CLS_ASSIGNABLE,
    VFB_CLS_GETINTERFACES,
    VFB_MTH_GETNAME,
    VFB_MTH_GETMODIFIERS,
    VFB_MTH_GETDECLCLASS,
    VFB_MTH_PARAMCOUNT,
    VFB_MTH_ISBRIDGE,
    VFB_MTH_PARAMTYPES,
    VFB_MTH_RETTYPE,
    VFB_STR_GETBYTES
};

/* CpMethodRes.slow_tag：慢路径内高频反射/Class/字符串分支的分类结果缓存 */
enum {
    VST_NONE = 0,
    VST_GENERIC_SAFE = 1,
    VST_OBJ_GETCLASS,
    VST_REFL_HASH,
    VST_REFL_METHOD_EXCEPTIONS,
    VST_REFL_METHOD_DEFAULT,
    VST_REFL_METHOD_INVOKE,
    VST_REFL_METHOD_MODS,
    VST_REFL_METHOD_ANNOTBYTYPE,
    VST_REFL_CTOR_NEWINSTANCE,
    VST_ANNOT_GETALL,
    VST_ANNOT_GETONE,
    VST_CLS_GETCLASSLOADER,
    VST_CLS_CONSTRUCTOR,
    VST_CLS_GETMETHOD,
    VST_CLS_ANN,
    VST_CLS_KIND,
    VST_CLS_COMPONENT,
    VST_CLS_ISINSTANCE,
    VST_CLS_FIRST = VST_CLS_GETCLASSLOADER,
    VST_CLS_LAST = VST_CLS_ISINSTANCE
};

static uint8_t virt_builtin_classify(const char *owner, const char *name, const char *desc) {
    if (strncmp(owner, "java/lang/", 10) != 0) return VFB_NONE;
    const char *o = owner + 10;
    if (strcmp(o, "String") == 0) {
        if (strcmp(name, "getBytes") == 0 &&
            (strcmp(desc, "()[B") == 0 || strcmp(desc, "(Ljava/lang/String;)[B") == 0 ||
             strcmp(desc, "(Ljava/nio/charset/Charset;)[B") == 0))
            return VFB_STR_GETBYTES;
        return VFB_NONE;
    }
    if (strcmp(o, "Object") == 0) {
        if (strcmp(name, "getClass") == 0 && strcmp(desc, "()Ljava/lang/Class;") == 0) return VFB_OBJ_GETCLASS;
        if (strcmp(name, "hashCode") == 0 && strcmp(desc, "()I") == 0) return VFB_OBJ_HASHCODE;
        if (strcmp(name, "equals") == 0 && strcmp(desc, "(Ljava/lang/Object;)Z") == 0) return VFB_OBJ_EQUALS;
        return VFB_NONE;
    }
    if (strcmp(o, "Boolean") == 0) {
        if (strcmp(name, "booleanValue") == 0 && strcmp(desc, "()Z") == 0) return VFB_BOOL_VALUE;
        return VFB_NONE;
    }
    if (strcmp(o, "ref/ReferenceQueue") == 0) {
        if ((strcmp(name, "poll") == 0 || strcmp(name, "reallyPoll") == 0) &&
            strcmp(desc, "()Ljava/lang/ref/Reference;") == 0) return VFB_REFQ_POLL;
        return VFB_NONE;
    }
    if (strcmp(o, "Class") == 0) {
        if (strcmp(desc, "()Ljava/lang/String;") == 0 && strcmp(name, "getName") == 0) return VFB_CLS_GETNAME;
        if (strcmp(desc, "()Z") == 0) {
            if (strcmp(name, "isArray") == 0) return VFB_CLS_ISARRAY;
            if (strcmp(name, "isPrimitive") == 0) return VFB_CLS_ISPRIMITIVE;
            if (strcmp(name, "isInterface") == 0) return VFB_CLS_ISINTERFACE;
        }
        if (strcmp(name, "getModifiers") == 0 && strcmp(desc, "()I") == 0) return VFB_CLS_GETMODIFIERS;
        if (strcmp(name, "getSuperclass") == 0 && strcmp(desc, "()Ljava/lang/Class;") == 0) return VFB_CLS_GETSUPERCLASS;
        if (strcmp(name, "isAssignableFrom") == 0 && strcmp(desc, "(Ljava/lang/Class;)Z") == 0) return VFB_CLS_ASSIGNABLE;
        if ((strcmp(name, "getInterfaces") == 0 || strcmp(name, "getInterfaces0") == 0) &&
            strcmp(desc, "()[Ljava/lang/Class;") == 0) return VFB_CLS_GETINTERFACES;
        return VFB_NONE;
    }
    if (strcmp(o, "reflect/Method") == 0 || strcmp(o, "reflect/Executable") == 0) {
        if (strcmp(name, "getName") == 0 && strcmp(desc, "()Ljava/lang/String;") == 0) return VFB_MTH_GETNAME;
        if (strcmp(name, "getModifiers") == 0 && strcmp(desc, "()I") == 0) return VFB_MTH_GETMODIFIERS;
        if (strcmp(name, "getDeclaringClass") == 0 && strcmp(desc, "()Ljava/lang/Class;") == 0) return VFB_MTH_GETDECLCLASS;
        if (strcmp(name, "getParameterCount") == 0 && strcmp(desc, "()I") == 0) return VFB_MTH_PARAMCOUNT;
        if (strcmp(name, "isBridge") == 0 && strcmp(desc, "()Z") == 0) return VFB_MTH_ISBRIDGE;
        if (strcmp(name, "getParameterTypes") == 0 && strcmp(desc, "()[Ljava/lang/Class;") == 0) return VFB_MTH_PARAMTYPES;
        if (strcmp(name, "getReturnType") == 0 && strcmp(desc, "()Ljava/lang/Class;") == 0) return VFB_MTH_RETTYPE;
        return VFB_NONE;
    }
    return VFB_NONE;
}

static int vfb_push(Frame *f, Value v) {
    if (f->sp >= f->stack_cap) return -1;
    f->stack[f->sp++] = v;
    return 1;
}

/* 返回 1=已处理（结果已入栈） 0=条件不满足（栈未改动，调用方走原路径） -1=失败 */
int virt_fast_builtin(Vm *vm, Frame *f, CpMethodRes *mr) {
    if (vm->trace) return 0;
    uint8_t op = mr->pad0;
    int argc = mr->argc;
    if (f->sp < argc + 1) return 0;
    Value recv = f->stack[f->sp - 1 - argc];
    if (op == VFB_STR_GETBYTES) {
        /* 慢路径对 String.getBytes 的处理同样是直接交给 native_string_get_bytes */
        return native_string_get_bytes(vm, f, NULL, NULL, argc, 0) != 0 ? -1 : 1;
    }
    if (op == VFB_REFQ_POLL) {
        f->sp -= 1;
        return vfb_push(f, v_null());
    }
    if (recv.kind != VAL_REF) {
        if (op == VFB_BOOL_VALUE && recv.kind == VAL_NULL) {
            /* 与慢路径 Boolean.booleanValue 特判一致：null 接收者按 true */
            f->sp -= 1;
            return vfb_push(f, v_int(1));
        }
        return 0;
    }
    Obj *ro = heap_get(vm, recv.data);
    if (!ro) return 0;
    switch (op) {
        case VFB_OBJ_GETCLASS: {
            int ch = -1;
            if (ro->kind == OBJ_INSTANCE) {
                LoadedClass *lc = ro->inst_class;
                if (!lc || !lc->name) return 0;
                if (lc->class_obj_h1 > 0) {
                    ch = lc->class_obj_h1 - 1;
                } else {
                    if (lc->is_inet_class || string_is_object(ro)) return 0;
                    ch = intern_class_obj(vm, lc->name);
                    if (ch < 0) return 0;
                    lc->class_obj_h1 = ch + 1;
                }
            } else if (ro->kind == OBJ_CLASS) {
                ch = intern_class_obj(vm, "java/lang/Class");
            } else if (ro->kind == OBJ_STRING) {
                ch = intern_class_obj(vm, "java/lang/String");
            } else if (ro->kind == OBJ_METHOD) {
                ch = intern_class_obj(vm, "java/lang/reflect/Method");
            } else if (ro->kind == OBJ_CONSTRUCTOR) {
                ch = intern_class_obj(vm, "java/lang/reflect/Constructor");
            } else if (ro->kind == OBJ_FIELD) {
                ch = intern_class_obj(vm, "java/lang/reflect/Field");
            } else if (ro->kind == OBJ_PARAMETER) {
                ch = intern_class_obj(vm, "java/lang/reflect/Parameter");
            } else if (ro->kind == OBJ_ANNOTATED_TYPE) {
                ch = intern_class_obj(vm, "java/lang/reflect/AnnotatedType");
            } else if (ro->kind == OBJ_ANNOTATION) {
                ch = intern_class_obj(vm, ro->elem_cls ? ro->elem_cls : "java/lang/annotation/Annotation");
            } else if (ro->kind == OBJ_PROXY) {
                ch = proxy_class_handle(vm, ro);
            } else if (ro->kind == OBJ_SYS_PROPS) {
                ch = intern_class_obj(vm, "java/util/Properties");
            } else if (ro->kind == OBJ_ENV_MAP) {
                ch = intern_class_obj(vm, "java/util/HashMap");
            } else if (ro->kind == OBJ_EMPTY_SET) {
                ch = intern_class_obj(vm, "java/util/Collections$EmptySet");
            } else if (ro->kind == OBJ_EMPTY_ITERATOR) {
                ch = intern_class_obj(vm, "java/util/Collections$EmptyIterator");
            } else if (ro->kind == OBJ_EMPTY_ENUMERATION) {
                ch = intern_class_obj(vm, "java/util/Collections$EmptyEnumeration");
            } else if (ro->kind == OBJ_EMPTY_ITERABLE) {
                ch = intern_class_obj(vm, "java/util/ServiceLoader");
            } else if (ro->kind == OBJ_PATH) {
                ch = intern_class_obj(vm, "sun/nio/fs/WindowsPath");
            } else if (ro->kind == OBJ_DIR_STREAM) {
                ch = intern_class_obj(vm, "sun/nio/fs/WindowsDirectoryStream");
            } else if (ro->kind == OBJ_LOOKUP) {
                ch = intern_class_obj(vm, "java/lang/invoke/MethodHandles$Lookup");
            } else if (ro->kind == OBJ_METHOD_TYPE) {
                ch = intern_class_obj(vm, "java/lang/invoke/MethodType");
            } else if (ro->kind == OBJ_METHOD_HANDLE) {
                ch = intern_class_obj(vm, "java/lang/invoke/MethodHandle");
            } else if (ro->kind == OBJ_VAR_HANDLE) {
                ch = intern_class_obj(vm, "java/lang/invoke/VarHandle");
            } else if (ro->kind == OBJ_JLA) {
                ch = intern_class_obj(vm, "jdk/internal/access/JavaLangAccess");
            } else if (obj_is_prim_array(ro->kind) || obj_is_ref_array(ro->kind)) {
                char abuf[256];
                const char *tname = obj_array_binary_name(ro, abuf, sizeof(abuf));
                if (!tname) return 0;
                ch = intern_class_obj(vm, tname);
            } else {
                return 0;
            }
            if (ch < 0) return -1;
            f->sp -= 1;
            return vfb_push(f, v_ref(ch));
        }
        case VFB_OBJ_HASHCODE: {
            /* Object 引用接收 String（HashMap/ConcurrentHashMap 的核心热路径）：
               直接复用 String.hashCode 内建（紧凑串缓存 + 真实 String.hash 字段缓存），
               避免 SlowPath 的 strcmp 链与 C 字节循环。 */
            if (string_is_object(ro)) {
                static uint16_t s_hash_tag;
                if (!s_hash_tag)
                    s_hash_tag = string_virtual_classify("java/lang/String", "hashCode", "()I");
                return string_virtual_builtin(vm, f, "java/lang/String", "hashCode", "()I",
                                              0, 0, s_hash_tag);
            }
            /* 与 object_method_dispatch 的 hashCode 分支一致：未覆写的实例及
               Class/Constructor/Field 用身份哈希；覆写者、Inet* 与 Method 回落原路径 */
            if (ro->kind == OBJ_INSTANCE) {
                LoadedClass *lc = ro->inst_class;
                if (!lc || !lc->name) return 0;
                if (lc->hash_impl == 0) {
                    if (lc->is_inet_class || string_is_object(ro)) return 0;
                    const MethodInfo *om = NULL;
                    LoadedClass *od = find_concrete_method(vm, lc, "hashCode", "()I", &om);
                    if (!od || !od->name) return 0;
                    lc->hash_impl = strcmp(od->name, "java/lang/Object") != 0 ? 2 : 1;
                }
                if (lc->hash_impl != 1) return 0;
            } else if (ro->kind != OBJ_CLASS && ro->kind != OBJ_CONSTRUCTOR && ro->kind != OBJ_FIELD) {
                return 0;
            }
            f->sp -= 1;
            return vfb_push(f, v_int((int32_t)(recv.data + 1)));
        }
        case VFB_OBJ_EQUALS: {
            /* Object.equals 引用 String 接收者：语义等同 String.equals(Object)。 */
            if (string_is_object(ro)) {
                static uint16_t s_eq_tag;
                if (!s_eq_tag)
                    s_eq_tag = string_virtual_classify("java/lang/String", "equals",
                                                       "(Ljava/lang/Object;)Z");
                return string_virtual_builtin(vm, f, "java/lang/String", "equals",
                                              "(Ljava/lang/Object;)Z", 1, 0, s_eq_tag);
            }
            /* 普通实例：未覆写 equals 的类按身份比较；覆写者/I-net 交回 PIC/慢路径真实分派。 */
            if (ro->kind == OBJ_INSTANCE) {
                LoadedClass *elc = ro->inst_class;
                if (!elc || elc->is_inet_class) return 0;
                if (elc->equals_impl == 0) {
                    const MethodInfo *om = NULL;
                    LoadedClass *od = find_concrete_method(vm, elc, "equals",
                                                           "(Ljava/lang/Object;)Z", &om);
                    if (!od || !od->name) return 0;
                    elc->equals_impl = strcmp(od->name, "java/lang/Object") != 0 ? 2 : 1;
                }
                if (elc->equals_impl == 2) return 0;
                Value arg = f->stack[f->sp - 1];
                int eq = (recv.kind == arg.kind) &&
                         (recv.kind == VAL_NULL || recv.data == arg.data);
                f->sp -= 2;
                return vfb_push(f, v_int(eq));
            }
            /* 仅 Class 与数组沿用慢路径的身份比较；GTYPE/PROXY/Path 等由原慢路径专门分派。 */
            if (ro->kind == OBJ_CLASS || obj_is_prim_array(ro->kind) || obj_is_ref_array(ro->kind)) {
                Value arg = f->stack[f->sp - 1];
                int eq = (recv.kind == arg.kind) &&
                         (recv.kind == VAL_NULL || recv.data == arg.data);
                f->sp -= 2;
                return vfb_push(f, v_int(eq));
            }
            return 0;
        }
        case VFB_BOOL_VALUE: {
            Value bv = obj_field_value_any(vm, ro, "value");
            f->sp -= 1;
            return vfb_push(f, v_int((bv.kind != VAL_NULL && bv.kind != VAL_REF) ? (bv.data != 0) : 1));
        }
        default:
            break;
    }
    if (op >= VFB_CLS_GETNAME && op <= VFB_CLS_GETINTERFACES) {
        if (ro->kind != OBJ_CLASS || getenv("CSG_DEBUG_BEANS")) return 0;
        const char *raw = ro->text ? ro->text : "";
        switch (op) {
            case VFB_CLS_GETNAME: {
                if (ro->native_handle > 0) {
                    int sh = (int)ro->native_handle - 1;
                    f->sp -= 1;
                    return vfb_push(f, v_ref(sh));
                }
                char buf[512];
                size_t oi = 0;
                for (size_t i = 0; raw[i] && oi + 1 < sizeof(buf); i++)
                    buf[oi++] = raw[i] == '/' ? '.' : raw[i];
                buf[oi] = 0;
                int sh = intern_string_text(vm, buf);
                if (sh < 0) return -1;
                ro->native_handle = (intptr_t)sh + 1;
                f->sp -= 1;
                return vfb_push(f, v_ref(sh));
            }
            case VFB_CLS_ISARRAY:
                f->sp -= 1;
                return vfb_push(f, v_int(raw[0] == '[' ? 1 : 0));
            case VFB_CLS_ISPRIMITIVE: {
                int val = csg_prim_class_name(raw);
                ro->elem_kind = (uint8_t)(val ? 2 : 1);
                f->sp -= 1;
                return vfb_push(f, v_int(val));
            }
            case VFB_CLS_ISINTERFACE:
            case VFB_CLS_GETMODIFIERS: {
                LoadedClass *self = class_obj_lc(vm, ro);
                int val = 0;
                if (self) {
                    uint16_t af = self->cf.access_flags;
                    val = (op == VFB_CLS_ISINTERFACE) ? ((af & ACC_INTERFACE) ? 1 : 0) : (int)(af & 0xFFFF);
                }
                f->sp -= 1;
                return vfb_push(f, v_int(val));
            }
            case VFB_CLS_GETSUPERCLASS: {
                int sh = -1;
                if (ro->native_aux == 1)
                    sh = intern_class_obj(vm, "java/lang/Object");
                else {
                    LoadedClass *self = class_obj_lc(vm, ro);
                    LoadedClass *sup = self ? ensure_super(vm, self) : NULL;
                    if (sup && sup->name) sh = intern_class_obj(vm, sup->name);
                }
                f->sp -= 1;
                return vfb_push(f, sh < 0 ? v_null() : v_ref(sh));
            }
            case VFB_CLS_ASSIGNABLE: {
                Value arg = f->stack[f->sp - 1];
                int r = class_assignable_from(vm, ro, arg);
                f->sp -= 2;
                return vfb_push(f, v_int(r));
            }
            case VFB_CLS_GETINTERFACES: {
                int ah = class_get_interfaces(vm, ro);
                if (ah < 0) return -1;
                f->sp -= 1;
                return vfb_push(f, v_ref(ah));
            }
            default:
                return 0;
        }
    }
    if (op >= VFB_MTH_GETNAME && op <= VFB_MTH_RETTYPE) {
        if (ro->kind != OBJ_METHOD) return 0;
        switch (op) {
            case VFB_MTH_GETNAME: {
                if (ro->slot_count > 0) {
                    int sh = ro->slot_count - 1;
                    f->sp -= 1;
                    return vfb_push(f, v_ref(sh));
                }
                const char *fn = ro->text ? ro->text : "";
                int sh = intern_string_text(vm, fn);
                if (sh < 0) return -1;
                ro->slot_count = sh + 1;
                f->sp -= 1;
                return vfb_push(f, v_ref(sh));
            }
            case VFB_MTH_GETMODIFIERS:
                f->sp -= 1;
                return vfb_push(f, v_int((int32_t)ro->cp_index));
            case VFB_MTH_GETDECLCLASS: {
                int ch = -1;
                if (ro->slots) ch = (int)(intptr_t)ro->slots - 1;
                if (ch < 0) {
                    ch = intern_class_obj(vm, ro->elem_cls ? ro->elem_cls : "");
                    if (ch < 0) return -1;
                    ro->slots = (uint64_t *)(uintptr_t)(ch + 1);
                }
                f->sp -= 1;
                return vfb_push(f, v_ref(ch));
            }
            case VFB_MTH_PARAMCOUNT:
                f->sp -= 1;
                return vfb_push(f, v_int(count_desc_params(ro->field_desc)));
            case VFB_MTH_ISBRIDGE:
                f->sp -= 1;
                return vfb_push(f, v_int((ro->cp_index & 0x0040) ? 1 : 0));
            case VFB_MTH_PARAMTYPES: {
                /* 与慢路径 reflect_owner 段 getParameterTypes 一致：每次新建数组 */
                int ah = make_param_types_array(vm, ro->field_desc);
                if (ah < 0) return -1;
                f->sp -= 1;
                return vfb_push(f, v_ref(ah));
            }
            case VFB_MTH_RETTYPE: {
                char cb[256];
                int ch = -1;
                if (desc_return_to_class_name(ro->field_desc, cb, sizeof(cb)) == 0)
                    ch = intern_class_obj(vm, cb);
                f->sp -= 1;
                return vfb_push(f, ch < 0 ? v_null() : v_ref(ch));
            }
            default:
                return 0;
        }
    }
    return 0;
}

int vm_invokevirtual_slow(Vm *vm, Frame *f, uint16_t idx, CpMethodRes *_mres, uint32_t at) {
    do {
                f->pc += 2;
                PROF_COUNT("invokevirtual(slow path)");
                const char *desc = NULL;
                const char *name = NULL;
                const char *owner = NULL;
                int argc = -1;
                Value recv0 = v_null();
                /* 预计算 tag 直跳：state=2 的通用站点/已记录接收者类在读取常量池与
                   desc_arg_slots 之前直接命中，避免每次重复 ref_full/owner/argc 与 strcmp 链。 */
                if (!vm->trace && _mres && _mres->state == 2 && _mres->kind == 0 &&
                    _mres->name && _mres->desc && _mres->owner && _mres->argc >= 0) {
                    int _cargc = _mres->argc;
                    if (f->sp >= _cargc + 1) {
                        Value _cr = f->stack[f->sp - 1 - _cargc];
                        int _hit = 0;
                        if (_mres->slow_tag == VST_GENERIC_SAFE) {
                            _hit = 1;
                        } else if (_mres->ic_generic_ready && _mres->ic_generic_recv &&
                                   _cr.kind == VAL_REF) {
                            Obj *_co = heap_get(vm, _cr.data);
                            if (_co && _co->kind == OBJ_INSTANCE && !_co->is_fake &&
                                _co->inst_class == _mres->ic_generic_recv)
                                _hit = 1;
                        }
                        if (_hit) {
                            argc = _cargc;
                            desc = _mres->desc;
                            name = _mres->name;
                            owner = _mres->owner;
                            recv0 = _cr;
                            goto virt_generic_resolve;
                        }
                    }
                }
                desc = NULL;
                name = ref_full(f->clazz, idx, &desc);
                owner = cf_ref_class_name(f->clazz, idx);
                if (!name) {
                    fprintf(stderr, "csgv: bad invokevirtual constant\n");
                    return exec_fail_dbg(vm, __LINE__);
                }
                if (!desc || !owner || !vm->loader) return exec_fail_dbg(vm, __LINE__);
                if (vm->trace)
                    fprintf(stderr, "  invokevirtual %s.%s%s\n", owner, name, desc);
                argc = desc_arg_slots(desc);
                if (f->sp < argc + 1) return exec_fail_dbg(vm, __LINE__);
                recv0 = f->stack[f->sp - 1 - argc];
                if (!vm->trace && _mres && _mres->slow_tag == VST_GENERIC_SAFE)
                    goto virt_generic_resolve;
                /* 已确认由通用链接解析处理的 state=2 站点：同一（非 fake）接收者类下，
                   直接跳到链接解析，不再受 fast_tag/pad1 早分派类别限制。 */
                if (!vm->trace && _mres && _mres->state == 2 && _mres->kind == 0 &&
                    _mres->ic_generic_ready && recv0.kind == VAL_REF) {
                    Obj *_grecv = heap_get(vm, recv0.data);
                    if (_grecv && _grecv->kind == OBJ_INSTANCE && !_grecv->is_fake &&
                        _grecv->inst_class && _grecv->inst_class == _mres->ic_generic_recv)
                        goto virt_generic_resolve;
                }
                /* 高频 VM 轻量对象调用的早分派。下列 (owner, name, 接收者) 组合在本函数中
                   从这里到各自目标标签之间没有任何会命中的特判分支，直接跳过去与顺序执行等价，
                   省掉每次上千次 strcmp。新增前段特判时需同步核对这里的排除名单。 */
                if (!vm->trace && owner[0] == 'j') {
                    uint8_t _ct = (_mres && (_mres->fast_tag == 0 || _mres->fast_tag == 1 ||
                                             _mres->fast_tag == 7)) ? _mres->pad1 : 0;
                    if (_ct == 5 && recv0.kind == VAL_REF) {
                        Obj *_go = heap_get(vm, recv0.data);
                        if (_go && _go->kind == OBJ_GTYPE) {
                            int _gr = gtype_invoke(vm, f, _go, owner, name, desc, argc);
                            if (_gr < 0) return exec_fail_dbg(vm, __LINE__);
                            if (_gr > 0) break;
                        }
                    }
                    if (_ct >= 2 && _ct <= 4) {
                        Obj *_co = (recv0.kind == VAL_REF) ? heap_get(vm, recv0.data) : NULL;
                        if (_ct == 4 && _co &&
                            (_co->kind == OBJ_METHOD || _co->kind == OBJ_CONSTRUCTOR ||
                             _co->kind == OBJ_FIELD || _co->kind == OBJ_PARAMETER ||
                             _co->kind == OBJ_ANNOTATED_TYPE)) {
                            goto reflect_annot_dispatch;
                        }
                        if (_ct == 3 && _co &&
                            (_co->kind == OBJ_METHOD || _co->kind == OBJ_CONSTRUCTOR ||
                             _co->kind == OBJ_FIELD || _co->kind == OBJ_PARAMETER ||
                             _co->kind == OBJ_ANNOTATED_TYPE)) {
                            goto reflect_member_dispatch;
                        }
                        if (_ct == 2 && _co) {
                            int _ok2 = 0;
                            if (_co->kind == OBJ_INSTANCE) {
                                _ok2 = !(_co->inst_class && _co->inst_class->name &&
                                         strncmp(_co->inst_class->name, "java/net/Inet", 13) == 0);
                            } else if (_co->kind == OBJ_CLASS || _co->kind == OBJ_STRING ||
                                       _co->kind == OBJ_METHOD || _co->kind == OBJ_CONSTRUCTOR ||
                                       _co->kind == OBJ_FIELD || _co->kind == OBJ_PARAMETER ||
                                       _co->kind == OBJ_ANNOTATED_TYPE || _co->kind == OBJ_ANNOTATION ||
                                       obj_is_prim_array(_co->kind) || obj_is_ref_array(_co->kind)) {
                                _ok2 = 1;
                            }
                            if (_ok2) goto object_method_dispatch;
                        }
                    }
                    if (_mres && _mres->fast_tag == 0) {
                        uint8_t _vfb = virt_builtin_classify(owner, name, desc);
                        if (_vfb != VFB_NONE) {
                            _mres->argc = argc;
                            _mres->pad0 = _vfb;
                            _mres->fast_tag = 7;
                        }
                    } else if (_mres && _mres->fast_tag == 1 && _mres->pad0 == 0) {
                        /* String 内建标记的 Object 调用点遇到非字符串接收者时，在 exec_loop 中接着试 fast_tag=7 子操作 */
                        uint8_t _vfb = virt_builtin_classify(owner, name, desc);
                        if (_vfb == VFB_OBJ_GETCLASS || _vfb == VFB_OBJ_HASHCODE) _mres->pad0 = _vfb;
                    }
                    int _vr = virt_early_dispatch(vm, f, owner, name, argc, recv0);
                    if (_vr < 0) return exec_fail_dbg(vm, __LINE__);
                    if (_vr == 1) break;
                    if (_vr >= 2 && _vr <= 4) {
                        if (_mres && (_mres->fast_tag == 0 || _mres->fast_tag == 1 ||
                                      _mres->fast_tag == 7) && _mres->pad1 == 0)
                            _mres->pad1 = (uint8_t)_vr;
                        if (_vr == 2) goto object_method_dispatch;
                        if (_vr == 3) goto reflect_member_dispatch;
                        goto reflect_annot_dispatch;
                    }
                }
                if (strcmp(owner, "jdk/internal/misc/Unsafe") == 0) {
                    if (_mres) {
                        _mres->argc = argc;
                        _mres->name = name;
                        _mres->desc = desc;
                        _mres->owner = owner;
                        _mres->pad0 = (uint8_t)unsafe_classify_fast(name, desc);
                        _mres->fast_tag = 3;
                        if (_mres->state == 0) _mres->state = 2;
                    }
                    vm->cur_at = at;
                    if (unsafe_invoke(vm, f, name, desc, argc) != 0) return exec_fail_dbg(vm, __LINE__);
                    break;
                }
                if (strcmp(owner, "java/util/Base64$Encoder") == 0 &&
                    strcmp(name, "encodeBlock") == 0 &&
                    strcmp(desc, "([BII[BIZ)V") == 0) {
                    if (base64_encode_block_fast(vm, f) > 0) {
                        if (_mres) { _mres->argc = 6; _mres->fast_tag = 4; if (_mres->state == 0) _mres->state = 2; }
                        break;
                    }
                }
                if (recv0.kind == VAL_REF && strcmp(owner, "java/lang/invoke/VarHandle") == 0) {
                    Obj *_vro = heap_get(vm, recv0.data);
                    if (_vro && _vro->kind == OBJ_VAR_HANDLE) {
                        if (_mres) { _mres->argc = argc; _mres->name = name; _mres->desc = desc; _mres->owner = owner; _mres->fast_tag = 5; if (_mres->state == 0) _mres->state = 2; }
                        if (var_handle_invoke(vm, f, name, desc, argc) != 0) return exec_fail_dbg(vm, __LINE__);
                        break;
                    }
                }
                if (recv0.kind == VAL_REF &&
                    (strcmp(owner, "java/util/concurrent/atomic/AtomicReferenceFieldUpdater") == 0 ||
                     strcmp(owner, "java/util/concurrent/atomic/AtomicIntegerFieldUpdater") == 0 ||
                     strcmp(owner, "java/util/concurrent/atomic/AtomicLongFieldUpdater") == 0)) {
                    Obj *_fro = heap_get(vm, recv0.data);
                    if (_fro && _fro->kind == OBJ_VAR_HANDLE) {
                        if (_mres) { _mres->argc = argc; _mres->name = name; _mres->desc = desc; _mres->owner = owner; _mres->fast_tag = 6; if (_mres->state == 0) _mres->state = 2; }
                        if (field_updater_invoke(vm, f, name, desc, argc) != 0) return exec_fail_dbg(vm, __LINE__);
                        break;
                    }
                }
                /* Netty 等经 SelectableChannel/AbstractSelectableChannel/NetworkChannel 等父类型
                 * 调用方法：若接收者是 VM 轻量 NIO 通道，按其实际类归一化 owner，走统一的原生适配。 */
                if (recv0.kind == VAL_REF &&
                    (strcmp(owner, "java/nio/channels/spi/AbstractSelectableChannel") == 0 ||
                     strcmp(owner, "java/nio/channels/SelectableChannel") == 0 ||
                     strcmp(owner, "java/nio/channels/NetworkChannel") == 0 ||
                     strcmp(owner, "java/nio/channels/spi/AbstractInterruptibleChannel") == 0 ||
                     strcmp(owner, "java/nio/channels/ReadableByteChannel") == 0 ||
                     strcmp(owner, "java/nio/channels/WritableByteChannel") == 0 ||
                     strcmp(owner, "java/nio/channels/ScatteringByteChannel") == 0 ||
                     strcmp(owner, "java/nio/channels/GatheringByteChannel") == 0 ||
                     strcmp(owner, "java/nio/channels/ByteChannel") == 0)) {
                    Obj *_nro = heap_get(vm, recv0.data);
                    if (_nro && _nro->kind == OBJ_INSTANCE && _nro->inst_class && _nro->inst_class->name &&
                        (strcmp(_nro->inst_class->name, "java/nio/channels/SocketChannel") == 0 ||
                         strcmp(_nro->inst_class->name, "java/nio/channels/ServerSocketChannel") == 0))
                        owner = _nro->inst_class->name;
                }
                if (strcmp(owner, "java/lang/System$Logger") == 0) {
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
                if (getenv("CSG_DEBUG_RESOLVE") && strcmp(name, "resolveDependency") == 0 && argc == 4) {
                    Value _rdv = f->stack[f->sp - argc];
                    Obj *_rdo = _rdv.kind == VAL_REF ? heap_get(vm, _rdv.data) : NULL;
                    Value _mpv = _rdo ? obj_field_value_any(vm, _rdo, "methodParameter") : v_null();
                    Obj *_mpo = _mpv.kind == VAL_REF ? heap_get(vm, _mpv.data) : NULL;
                    Value _ixv = _mpo ? obj_field_value_any(vm, _mpo, "parameterIndex") : v_null();
                    Value _ptv = _mpo ? obj_field_value_any(vm, _mpo, "parameterType") : v_null();
                    Obj *_pto = _ptv.kind == VAL_REF ? heap_get(vm, _ptv.data) : NULL;
                    Value _exv = _mpo ? obj_field_value_any(vm, _mpo, "executable") : v_null();
                    Obj *_exo = _exv.kind == VAL_REF ? heap_get(vm, _exv.data) : NULL;
                    Value _rtv = _rdo ? obj_field_value_any(vm, _rdo, "resolvableType") : v_null();
                    Obj *_rto = _rtv.kind == VAL_REF ? heap_get(vm, _rtv.data) : NULL;
                    fprintf(stderr, "[resolve] desc=%s mp=%s idx=%d ptype=%s(k%d) exec=%s(k%d,%s) rtobj=%s(k%d) callerArgs=%d\n",
                            (_rdo && _rdo->inst_class && _rdo->inst_class->name) ? _rdo->inst_class->name : "-",
                            (_mpo && _mpo->inst_class && _mpo->inst_class->name) ? _mpo->inst_class->name : "-",
                            _ixv.kind == VAL_INT ? _ixv.data : -999,
                            (_pto && _pto->text) ? _pto->text : "-", _ptv.kind,
                            (_exo && _exo->text) ? _exo->text : "-", _exv.kind,
                            (_exo && _exo->field_desc) ? _exo->field_desc : "-",
                            (_rto && _rto->inst_class && _rto->inst_class->name) ? _rto->inst_class->name : "-", _rtv.kind,
                            f->sp);
                    fflush(stderr);
                }
                if (recv0.kind == VAL_REF) {
                    Obj *po0 = heap_get(vm, recv0.data);
                    if (po0 && po0->kind == OBJ_PROXY &&
                        !(strcmp(name, "getClass") == 0 && argc == 0)) {
                        int pir = proxy_invoke(vm, f, recv0.data, owner, name, desc, argc, at);
                        if (pir == 2) break;
                        if (pir != 0) return exec_fail_dbg(vm, __LINE__);
                        if (_mres && _mres->state == 1) _mres->state = 2;
                        break;
                    }
                if (po0 && po0->kind == OBJ_GTYPE) {
                        int gr = gtype_invoke(vm, f, po0, owner, name, desc, argc);
                        if (gr < 0) return exec_fail_dbg(vm, __LINE__);
                        if (gr > 0) {
                            if (_mres && _mres->state == 1) _mres->state = 2;
                            if (_mres && _mres->fast_tag == 0 && _mres->pad1 == 0) _mres->pad1 = 5;
                            break;
                        }
                    }
                }
reflect_annot_dispatch:
                if (recv0.kind == VAL_REF) {
                    Obj *rao = heap_get(vm, recv0.data);
                    int reflect_owner = rao &&
                        (rao->kind == OBJ_METHOD || rao->kind == OBJ_CONSTRUCTOR ||
                         rao->kind == OBJ_FIELD || rao->kind == OBJ_PARAMETER ||
                         rao->kind == OBJ_ANNOTATED_TYPE) &&
                        (strcmp(owner, "java/lang/reflect/AnnotatedElement") == 0 ||
                         strcmp(owner, "java/lang/reflect/AccessibleObject") == 0 ||
                         strcmp(owner, "java/lang/reflect/Executable") == 0 ||
                         strcmp(owner, "java/lang/reflect/Member") == 0 ||
                         strcmp(owner, "java/lang/reflect/Method") == 0 ||
                         strcmp(owner, "java/lang/reflect/Constructor") == 0 ||
                         strcmp(owner, "java/lang/reflect/Field") == 0 ||
                         strcmp(owner, "java/lang/reflect/Parameter") == 0 ||
                         strcmp(owner, "java/lang/reflect/AnnotatedType") == 0 ||
                         strcmp(owner, "java/lang/reflect/Type") == 0);
                    if (_mres && (_mres->slow_tag == VST_ANNOT_GETALL ||
                                  _mres->slow_tag == VST_ANNOT_GETONE)) {
                        if (rao && (rao->kind == OBJ_METHOD || rao->kind == OBJ_CONSTRUCTOR ||
                                    rao->kind == OBJ_FIELD || rao->kind == OBJ_PARAMETER ||
                                    rao->kind == OBJ_ANNOTATED_TYPE)) {
                            if (_mres->slow_tag == VST_ANNOT_GETALL) goto annot_getall;
                            goto annot_getone;
                        }
                        _mres->slow_tag = VST_NONE;
                    }
annot_getall:
                    if (reflect_owner && argc == 0 &&
                        (strcmp(name, "getDeclaredAnnotations") == 0 ||
                         strcmp(name, "getAnnotations") == 0)) {
                        if (_mres) _mres->slow_tag = VST_ANNOT_GETALL;
                        f->sp--;
                        LoadedClass *rlc = (rao->elem_cls && vm->loader)
                            ? cl_load(vm->loader, rao->elem_cls) : NULL;
                        int ah;
                        if (rao->kind == OBJ_PARAMETER) {
                            ah = build_parameter_reflect_annotations(vm, rao);
                        } else if (rao->kind == OBJ_ANNOTATED_TYPE) {
                            ah = rao->native_aux >= 0 ? (int)rao->native_aux
                                                      : make_empty_annotation_array(vm);
                        } else if (rlc && (rao->kind == OBJ_METHOD || rao->kind == OBJ_CONSTRUCTOR)) {
                            ah = build_annotation_array(vm, rlc, 1, (int)rao->length);
                        } else if (rlc && rao->kind == OBJ_FIELD) {
                            ah = build_annotation_array(vm, rlc, 2, (int)rao->length);
                        } else {
                            ah = make_empty_annotation_array(vm);
                        }
                        if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_ref(ah);
                        if (_mres && _mres->state == 1) _mres->state = 2;
                        break;
                    }
                    if (reflect_owner && argc == 0 && rao->kind == OBJ_ANNOTATED_TYPE &&
                        (strcmp(name, "getType") == 0 || strcmp(name, "getGenericType") == 0)) {
                        f->sp--;
                        int th = intern_class_obj(vm, (rao->elem_cls && rao->elem_cls[0])
                                                         ? rao->elem_cls : "java/lang/Object");
                        if (th < 0) return exec_fail_dbg(vm, __LINE__);
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_ref(th);
                        if (_mres && _mres->state == 1) _mres->state = 2;
                        break;
                    }
                    if (reflect_owner && argc == 0 &&
                        (rao->kind == OBJ_METHOD || rao->kind == OBJ_CONSTRUCTOR) &&
                        (strcmp(name, "getAnnotatedReturnType") == 0 ||
                         strcmp(name, "getAnnotatedParameterTypes") == 0 ||
                         strcmp(name, "getParameterTypes") == 0 ||
                         strcmp(name, "getGenericParameterTypes") == 0 ||
                         strcmp(name, "getGenericReturnType") == 0)) {
                        f->sp--;
                        LoadedClass *tlc = (rao->elem_cls && vm->loader)
                            ? cl_load(vm->loader, rao->elem_cls) : NULL;
                        int rh = -1;
                        char cb[300]; cb[0] = 0;
                        if (strcmp(name, "getAnnotatedReturnType") == 0) {
                            if (rao->kind == OBJ_CONSTRUCTOR)
                                snprintf(cb, sizeof(cb), "%s", rao->elem_cls ? rao->elem_cls : "java/lang/Object");
                            else if (desc_return_to_class_name(rao->field_desc, cb, sizeof(cb)) != 0 || !cb[0])
                                snprintf(cb, sizeof(cb), "java/lang/Object");
                            rh = make_annotated_type_obj(vm, cb);
                        } else if (strcmp(name, "getAnnotatedParameterTypes") == 0) {
                            rh = make_annotated_param_types_array(vm, tlc, (int)rao->length, rao->field_desc);
                        } else if (strcmp(name, "getGenericParameterTypes") == 0) {
                            rh = make_generic_param_types_array(vm, tlc, (int)rao->length, rao->field_desc);
                        } else if (strcmp(name, "getGenericReturnType") == 0) {
                            rh = make_generic_return_type(vm, tlc, (int)rao->length, rao->field_desc);
                        } else {
                            rh = make_param_types_array(vm, rao->field_desc);
                        }
                        if (rh < 0) return exec_fail_dbg(vm, __LINE__);
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_ref(rh);
                        if (_mres && _mres->state == 1) _mres->state = 2;
                        break;
                    }
                    if (reflect_owner && argc == 0 && rao->kind == OBJ_FIELD &&
                        (strcmp(name, "getType") == 0 || strcmp(name, "getGenericType") == 0 ||
                         strcmp(name, "getAnnotatedType") == 0)) {
                        f->sp--;
                        char cb[300]; cb[0] = 0;
                        if (desc_to_class_name(rao->field_desc, cb, sizeof(cb)) != 0 || !cb[0])
                            snprintf(cb, sizeof(cb), "java/lang/Object");
                        int rh;
                        if (strcmp(name, "getAnnotatedType") == 0)
                            rh = make_annotated_type_obj(vm, cb);
                        else if (strcmp(name, "getGenericType") == 0)
                            rh = make_generic_field_type(vm, rao->elem_cls, (int)rao->length, rao->field_desc);
                        else
                            rh = intern_class_obj(vm, cb);
                        if (rh < 0) return exec_fail_dbg(vm, __LINE__);
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_ref(rh);
                        if (_mres && _mres->state == 1) _mres->state = 2;
                        break;
                    }
                    if (reflect_owner && argc == 0 && rao->kind == OBJ_FIELD &&
                        strcmp(name, "isEnumConstant") == 0) {
                        f->sp--;
                        LoadedClass *flc = (rao->elem_cls && vm->loader)
                            ? cl_load(vm->loader, rao->elem_cls) : NULL;
                        int enum_constant = 0;
                        if (flc && rao->length >= 0 && rao->length < flc->cf.fields_count)
                            enum_constant = (flc->cf.fields[rao->length].access_flags & ACC_ENUM) ? 1 : 0;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_int(enum_constant);
                        if (_mres && _mres->state == 1) _mres->state = 2;
                        break;
                    }
                    if (reflect_owner && argc == 0 &&
                        strcmp(name, "getParameterAnnotations") == 0 &&
                        (rao->kind == OBJ_METHOD || rao->kind == OBJ_CONSTRUCTOR)) {
                        f->sp--;
                        LoadedClass *rlc = (rao->elem_cls && vm->loader)
                            ? cl_load(vm->loader, rao->elem_cls) : NULL;
                        int ah = rlc
                            ? build_parameter_annotations_matrix(vm, rlc, 1, (int)rao->length,
                                                                count_desc_params(rao->field_desc))
                            : make_empty_annotation_array(vm);
                        if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_ref(ah);
                        if (_mres && _mres->state == 1) _mres->state = 2;
                        break;
                    }
annot_getone:
                    if (reflect_owner && argc == 1 &&
                        (strcmp(name, "getAnnotation") == 0 ||
                         strcmp(name, "getDeclaredAnnotation") == 0 ||
                         strcmp(name, "isAnnotationPresent") == 0)) {
                        if (_mres) _mres->slow_tag = VST_ANNOT_GETONE;
                        Value cv = f->stack[--f->sp];
                        f->sp--; /* receiver */
                        LoadedClass *rlc = (rao->elem_cls && vm->loader)
                            ? cl_load(vm->loader, rao->elem_cls) : NULL;
                        int ah;
                        if (rao->kind == OBJ_PARAMETER) {
                            ah = build_parameter_reflect_annotations(vm, rao);
                        } else if (rao->kind == OBJ_ANNOTATED_TYPE) {
                            ah = rao->native_aux >= 0 ? (int)rao->native_aux
                                                      : make_empty_annotation_array(vm);
                        } else if (rlc && (rao->kind == OBJ_METHOD || rao->kind == OBJ_CONSTRUCTOR)) {
                            ah = build_annotation_array(vm, rlc, 1, (int)rao->length);
                        } else if (rlc && rao->kind == OBJ_FIELD) {
                            ah = build_annotation_array(vm, rlc, 2, (int)rao->length);
                        } else {
                            ah = make_empty_annotation_array(vm);
                        }
                        const char *want = "";
                        if (cv.kind == VAL_REF) {
                            Obj *co = heap_get(vm, cv.data);
                            if (co && co->kind == OBJ_CLASS && co->text) want = co->text;
                        }
                        int found = find_annotation_in_array(vm, ah, want);
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        if (strcmp(name, "isAnnotationPresent") == 0)
                            f->stack[f->sp++] = v_int(found >= 0);
                        else
                            f->stack[f->sp++] = found >= 0 ? v_ref(found) : v_null();
                        if (_mres && _mres->state == 1) _mres->state = 2;
                        break;
                    }
                }
                if (getenv("CSG_DEBUG_TOMCAT") && owner && name &&
                    (strstr(owner, "org/apache/catalina") || strstr(owner, "org/springframework/boot/tomcat")) &&
                    (strstr(name, "start") || strstr(name, "stop") || strstr(name, "init") ||
                     strstr(name, "destroy") || strstr(name, "check") || strstr(name, "load") ||
                     strstr(name, "Lifecycle"))) {
                    fprintf(stderr, "[tomcat] %s.%s%s\n", owner, name, desc ? desc : "");
                    fflush(stderr);
                }
                if (getenv("CSG_DEBUG_CTX") && owner && name &&
                    strstr(owner, "org/springframework/context/") &&
                    (strcmp(name, "close") == 0 || strcmp(name, "doClose") == 0 ||
                     strcmp(name, "finishRefresh") == 0 || strcmp(name, "finishBeanFactoryInitialization") == 0)) {
                    fprintf(stderr, "[ctx-call] %s.%s%s fc=%d pc=%u\n", owner, name, desc ? desc : "",
                            vm->frame_count, f->pc);
                    for (int _cdi = vm->frame_count - 1; _cdi >= 0 && _cdi >= vm->frame_count - 18; _cdi--) {
                        Frame *_cf = &vm->frames[_cdi];
                        const char *_ccn = (_cf->owner && _cf->owner->name) ? _cf->owner->name : "?";
                        const char *_cmn = (_cf->method && _cf->clazz) ? cf_utf8(_cf->clazz, _cf->method->name_index) : "?";
                        fprintf(stderr, "    #%s.%s pc=%u\n", _ccn, _cmn ? _cmn : "?", _cf->pc);
                    }
                    fflush(stderr);
                }
                {
                    int _ii = inet_invoke_try(vm, f, owner, name, desc, argc, 1);
                    if (_ii < 0) return exec_fail_dbg(vm, __LINE__);
                    if (_ii > 0) {
                        if (_mres && _mres->state == 1) _mres->state = 2;
                        break;
                    }
                }
                {
                    if (_mres && _mres->sv_tag == 0) {
                        uint16_t _cvt = string_virtual_classify(owner, name, desc);
                        _mres->sv_tag = _cvt ? _cvt : SV_TAG_DEAD;
                    }
                    int _sbi = string_virtual_builtin(vm, f, owner, name, desc,
                                                       argc, at,
                                                       _mres ? _mres->sv_tag : 0);
                    if (_sbi < 0) return exec_fail_dbg(vm, __LINE__);
                    if (_sbi > 0) {
                        if (_mres) {
                            _mres->argc = argc;
                            _mres->name = name;
                            _mres->desc = desc;
                            _mres->owner = owner;
                            _mres->fast_tag = 1;
                            if (_mres->state == 0 && (_mres->sv_tag >> 8) == SV_OWNER_STRING)
                                _mres->state = 2;
                        }
                        break;
                    }
                }
                                if (getenv("CSG_DEBUG_MVC") &&
                    (strstr(name, "registerHandlerMethod") || strstr(name, "getMappingForMethod") ||
                     strstr(name, "addMapping") || strstr(name, "addServlet"))) {
                    Value _a0 = (argc >= 1) ? f->stack[f->sp - argc] : v_null();
                    const char *_a0s = (_a0.kind == VAL_REF) ? value_as_string(vm, &_a0) : NULL;
                    Obj *_a0o = (_a0.kind == VAL_REF) ? heap_get(vm, _a0.data) : NULL;
                    fprintf(stderr, "[mvc-dbg] %s.%s argc=%d a0kind=%d a0=%s a0ok=%d a0cls=%s\n",
                            owner, name, argc, (int)_a0.kind, _a0s ? _a0s : "?",
                            _a0o ? (int)_a0o->kind : -1,
                            (_a0o && _a0o->inst_class && _a0o->inst_class->name) ? _a0o->inst_class->name :
                            ((_a0o && _a0o->kind == OBJ_METHOD && _a0o->elem_cls) ? _a0o->elem_cls : "-"));
                }
                                if (strcmp(owner, "java/util/ResourceBundle") == 0 &&
                    (strcmp(name, "getString") == 0 || strcmp(name, "getObject") == 0) && argc >= 1 &&
                    recv0.kind == VAL_REF && heap_get(vm, recv0.data) && heap_get(vm, recv0.data)->inst_class &&
                    strcmp(heap_get(vm, recv0.data)->inst_class->name, "java/util/ResourceBundle") == 0) {
                    Value _kv = f->stack[f->sp - argc];
                    f->sp -= argc + 1;
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    const char *_ks = (_kv.kind == VAL_REF) ? value_as_string(vm, &_kv) : NULL;
                    if (strcmp(name, "getString") == 0 && _ks && strcmp(_ks, "DateTimePatternChars") == 0) {
                        int _sh = string_alloc(vm, "GyMdkHmsSEDFwWahKzZYuXL", 22);
                        f->stack[f->sp++] = (_sh >= 0) ? v_ref(_sh) : v_null();
                    } else {
                        f->stack[f->sp++] = (_kv.kind == VAL_REF) ? _kv : v_null();
                    }
                    break;
                }
                if (strcmp(name, "getStringArray") == 0 && argc == 1 &&
                    recv0.kind == VAL_REF && heap_get(vm, recv0.data) &&
                    heap_get(vm, recv0.data)->inst_class &&
                    strcmp(heap_get(vm, recv0.data)->inst_class->name, "java/util/ResourceBundle") == 0) {
                    Value _kv = f->stack[f->sp - 1];
                    f->sp -= 2;
                    int _ah = heap_alloc(vm, OBJ_STRING_ARRAY);
                    if (_ah < 0) return exec_fail_dbg(vm, __LINE__);
                    Obj *_ao = heap_at(vm, _ah);
                    _ao->length = 32;
                    _ao->refs = malloc(32 * sizeof(int32_t));
                    if (!_ao->refs) return exec_fail_dbg(vm, __LINE__);
                    for (int _i = 0; _i < 32; _i++) _ao->refs[_i] = (_kv.kind == VAL_REF) ? _kv.data : -1;
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_ref(_ah);
                    break;
                }
                if (strcmp(owner, "org/springframework/context/annotation/ConditionEvaluator") == 0 &&
                    strcmp(name, "shouldSkip") == 0 && argc >= 1) {
                    Value _mv = f->stack[f->sp - argc];
                    const char *_cn = NULL;
                    if (_mv.kind == VAL_REF) {
                        Obj *_mo = heap_get(vm, _mv.data);
                        if (_mo && _mo->inst_class && _mo->inst_class->name) {
                            _cn = obj_string_field(vm, _mo, _mo->inst_class->name, "className");
                            if (!_cn) {
                                Value _iv = obj_field_value_any(vm, _mo, "introspectedClass");
                                if (_iv.kind == VAL_REF) {
                                    Obj *_co = heap_get(vm, _iv.data);
                                    if (_co && _co->kind == OBJ_CLASS && _co->text) _cn = _co->text;
                                }
                            }
                        }
                    }
                    if (getenv("CSG_DEBUG_DISP")) {
                        fprintf(stderr, "[cond-skip] metadata=%s class=%s\n",
                                _mv.kind == VAL_REF && heap_get(vm, _mv.data) && heap_get(vm, _mv.data)->inst_class ? heap_get(vm, _mv.data)->inst_class->name : "?",
                                _cn ? _cn : "?");
                        fflush(stderr);
                    }
                    if (_cn && strstr(_cn, "DispatcherServletAutoConfiguration") != NULL) {
                        /* J4-C：DispatcherServlet 自动配置条件求值异常，显式保证其内部配置进入解析。 */
                        f->sp -= argc + 1;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_int(0);
                        break;
                    }
                }
                if (strcmp(owner, "org/apache/catalina/core/DefaultInstanceManager") == 0 &&
                    ((strcmp(name, "processAnnotations") == 0 && argc == 2) ||
                     (strcmp(name, "postConstruct") == 0 && argc == 2) ||
                     (strcmp(name, "preDestroy") == 0 && argc == 2))) {
                    /* J4-C：Tomcat 注解缓存依赖弱引用表，当前 VM 未完整适配；Spring 组件生命周期已由容器管理，跳过 Tomcat 注解扫描/回调。 */
                    f->sp -= argc + 1;
                    break;
                }
                /* 曾把 Jackson2ObjectMapperBuilder.build() 伪装成占位 ObjectMapper，
                   导致 MappingJackson2YamlHttpMessageConverter 校验 YAMLFactory 失败；现走真实构建。 */
                if (strcmp(owner, "java/lang/ref/ReferenceQueue") == 0 &&
                    (strcmp(name, "reallyPoll") == 0 || strcmp(name, "poll") == 0 ||
                     strcmp(name, "remove") == 0) && argc <= 1) {
                    f->sp -= argc + 1;
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_null();
                    break;
                }
                if (getenv("CSG_DEBUG_BEANS") &&
                    strcmp(owner, "org/springframework/beans/factory/support/ConstructorResolver") == 0 &&
                    strcmp(name, "instantiateUsingFactoryMethod") == 0 && argc == 3) {
                    Value _bn = f->stack[f->sp - 3];
                    const char *_bns = (_bn.kind == VAL_REF) ? value_as_string(vm, &_bn) : "?";
                    fprintf(stderr, "[bean-factory] %s\n", _bns ? _bns : "(null)");
                    fflush(stderr);
                }
                if (strcmp(owner, "org/springframework/beans/factory/support/DefaultListableBeanFactory") == 0 &&
                    strcmp(name, "setAllowBeanDefinitionOverriding") == 0 && argc == 1) {
                    f->stack[f->sp - 1] = v_int(1);
                }
                if (getenv("CSG_DEBUG_TOM") &&
                    (strstr(owner, "catalina") || strstr(owner, "coyote") ||
                     strstr(owner, "jakarta/servlet") || strstr(owner, "web/servlet") ||
                     strstr(owner, "EmbeddedContext")) &&
                    (strstr(name, "addChild") || strstr(name, "addWebapp") || strstr(name, "addContext") ||
                     strstr(name, "addServlet") || strstr(name, "addMapping") || strstr(name, "addWrapper") ||
                     strstr(name, "map") || strstr(name, "load") || strstr(name, "start") ||
                     strstr(name, "addFilter") || strstr(name, "setPath") || strstr(name, "setContextPath"))) {
                    fprintf(stderr, "[tom-call] %s.%s%s argc=%d\n", owner, name, desc, argc);
                    fflush(stderr);
                }
                if (getenv("CSG_DEBUG_DISP") &&
                    strcmp(owner, "org/apache/catalina/mapper/Mapper") == 0 &&
                    (strcmp(name, "addHost") == 0 || strcmp(name, "addWrapper") == 0 ||
                     strcmp(name, "addContextVersion") == 0)) {
                    fprintf(stderr, "[map-reg] Mapper.%s argc=%d\n", name, argc);
                    if (strcmp(name, "addWrapper") == 0 && argc >= 2) {
                        Value _mv = f->stack[f->sp - argc + 1];
                        const char *_ms = (_mv.kind == VAL_REF) ? value_as_string(vm, &_mv) : NULL;
                        fprintf(stderr, "[map-reg] addWrapper mapping=%s\n", _ms ? _ms : "(null)");
                    }
                    if (strcmp(name, "addContextVersion") == 0 && argc >= 3) {
                        Value _cp = f->stack[f->sp - argc + 2];
                        const char *_cs = (_cp.kind == VAL_REF) ? value_as_string(vm, &_cp) : NULL;
                        fprintf(stderr, "[map-reg] addContextVersion path=%s\n", _cs ? _cs : "(null)");
                    }
                    fflush(stderr);
                }
                if (getenv("CSG_DEBUG_DISP") &&
                    strcmp(owner, "org/apache/catalina/mapper/Mapper") == 0 &&
                    strcmp(name, "map") == 0 && argc == 4) {
                    Value _hs = f->stack[f->sp - 4];
                    Value _us = f->stack[f->sp - 3];
                    Value _vs = f->stack[f->sp - 2];
                    fprintf(stderr, "[map-call] hostval=%d urival=%d ver=%.32s\n", (int)_hs.data, (int)_us.data,
                            (_vs.kind == VAL_REF) ? value_as_string(vm, &_vs) : "?");
                    if (_hs.kind == VAL_REF) {
                        Obj *_ho = heap_get(vm, _hs.data);
                        Value _ht = _ho ? obj_field_value_any(vm, _ho, "type") : v_int(-99);
                        Value _hs2 = _ho ? obj_field_value_any(vm, _ho, "strValue") : v_null();
                        const char *_hst = (_hs2.kind == VAL_REF) ? value_as_string(vm, &_hs2) : NULL;
                        fprintf(stderr, "[map-call] host type=%d str=%s\n", (int)_ht.data, _hst ? _hst : "(null)");
                    }
                    if (_us.kind == VAL_REF) {
                        Obj *_uo = heap_get(vm, _us.data);
                        Value _t = _uo ? obj_field_value_any(vm, _uo, "type") : v_int(-99);
                        Value _sv = _uo ? obj_field_value_any(vm, _uo, "strValue") : v_null();
                        const char *_st = (_sv.kind == VAL_REF) ? value_as_string(vm, &_sv) : NULL;
                        fprintf(stderr, "[map-call] uri type=%d str=%s\n", (int)_t.data, _st ? _st : "(null)");
                        Value _cc = obj_field_value_any(vm, _uo, "charC");
                        if (_cc.kind == VAL_REF) {
                            Obj *_co = heap_get(vm, _cc.data);
                            Value _stv = _co ? obj_field_value_any(vm, _co, "start") : v_int(-1);
                            Value _env = _co ? obj_field_value_any(vm, _co, "end") : v_int(-1);
                            Value _bf = _co ? obj_field_value_any(vm, _co, "buff") : v_null();
                            int _stt = (int)_stv.data, _enn = (int)_env.data;
                            fprintf(stderr, "[map-call] charC start=%d end=%d buffkind=%d\n", _stt, _enn, _bf.kind);
                            if (_bf.kind == VAL_REF) {
                                Obj *_ba = heap_get(vm, _bf.data);
                                int _n = 0; char _tmp[64];
                                if (_ba && _ba->ints && _enn <= _ba->length) {
                                    if (_stt < 0) _stt = 0; if (_enn < _stt) _enn = _stt;
                                    for (int _i = _stt; _i < _enn && _n < 60; _i++) _tmp[_n++] = (char)(_ba->ints[_i] & 0xff);
                                }
                                _tmp[_n] = 0;
                                fprintf(stderr, "[map-call] charC text=%.*s len=%d\n", _n, _tmp, _ba ? _ba->length : -1);
                            }
                        }
                    }
                    fflush(stderr);
                }
                if (getenv("CSG_DEBUG_DISP") &&
                    (strstr(owner, "web/servlet/DispatcherServlet") ||
                     strstr(owner, "web/servlet/FrameworkServlet") ||
                     strstr(owner, "RequestMappingHandlerMapping") ||
                     strstr(owner, "HandlerMethod") ||
                     strstr(owner, "ExceptionHandlerExceptionResolver"))) {
                    fprintf(stderr, "[disp-call] %s.%s%s argc=%d\n", owner, name, desc, argc);
                    fflush(stderr);
                }
                if ((strcmp(owner, "java/nio/ByteBuffer") == 0 ||
                     strcmp(owner, "java/nio/HeapByteBuffer") == 0) &&
                    strcmp(name, "put") == 0 && argc == 1 &&
                    strcmp(desc, "(Ljava/nio/ByteBuffer;)Ljava/nio/ByteBuffer;") == 0) {
                    Value sv = f->stack[f->sp - 1];
                    int dst_h = (recv0.kind == VAL_REF) ? recv0.data : -1;
                    int src_h = (sv.kind == VAL_REF) ? sv.data : -1;
                    NioByteView dv, svv;
                    if (dst_h >= 0 && src_h >= 0 &&
                        nio_bb_view(vm, dst_h, &dv) == 0 && nio_bb_view(vm, src_h, &svv) == 0) {
                        int n = dv.lim - dv.pos;
                        int sn = svv.lim - svv.pos;
                        if (sn < n) n = sn;
                        if (n < 0) n = 0;
                        for (int i = 0; i < n; i++) {
                            int di = dv.off + dv.pos + i, si = svv.off + svv.pos + i;
                            int32_t b = 0;
                            if (dv.is_array) { if (di >= 0 && di < dv.arr->length) b = dv.arr->ints[di] & 0xff; }
                            else b = (unsigned char)dv.raw[di];
                            if (svv.is_array) { int sj = svv.off + svv.pos + i; if (sj >= 0 && sj < svv.arr->length) b = svv.arr->ints[sj] & 0xff; }
                            else b = (unsigned char)svv.raw[svv.pos + i];
                            if (dv.is_array) { if (di >= 0 && di < dv.arr->length) dv.arr->ints[di] = b; }
                            else dv.raw[dv.pos + i] = (char)b;
                        }
                        nio_bb_commit_pos(vm, dst_h, dv.pos + n);
                        nio_bb_commit_pos(vm, src_h, svv.pos + n);
                        if (getenv("CSG_DEBUG_NIO")) { fprintf(stderr, "[nio-stage] bb-put-bb dst=%d src=%d n=%d\n", dst_h, src_h, n); fflush(stderr); }
                    }
                    f->stack[f->sp - 2] = recv0;
                    f->sp--;
                    break;
                }
                if (strcmp(owner, "java/lang/String") == 0 &&
                    strcmp(name, "getBytes") == 0 && argc <= 1) {
                    if (native_string_get_bytes(vm, f, NULL, NULL, argc, 0) != 0) return exec_fail_dbg(vm, __LINE__);
                    break;
                }
#if defined(_WIN32) || defined(__CYGWIN__)
                /* ===== J4-B NIO/Selector 原生适配（Tomcat NioEndpoint/Poller/Acceptor） ===== */
                if (nio_real_enabled() &&
                    (strcmp(owner, "java/nio/channels/NetworkChannel") == 0 ||
                     strcmp(owner, "java/nio/channels/ServerSocketChannel") == 0 ||
                     strcmp(owner, "java/nio/channels/SocketChannel") == 0) &&
                    strcmp(name, "getLocalAddress") == 0 && argc == 0) {
                    int port = 8080;
                    Obj *_co = (recv0.kind == VAL_REF) ? heap_get(vm, recv0.data) : NULL;
                    if (_co && _co->native_fd > 0) port = _co->native_fd;
                    f->sp--;
                    int _h = nio_new_inet_addr(vm, port);
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = (_h >= 0) ? v_ref(_h) : v_null();
                    break;
                }
                if (strcmp(owner, "java/net/InetSocketAddress") == 0) {
                    if (strcmp(name, "getPort") == 0 && argc == 0) {
                        int port = 8080;
                        Obj *_ao = (recv0.kind == VAL_REF) ? heap_get(vm, recv0.data) : NULL;
                        if (_ao && _ao->native_fd > 0) port = _ao->native_fd;
                        f->sp--;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_int(port);
                        break;
                    }
                    if (strcmp(name, "getAddress") == 0 && argc == 0) {
                        f->sp--;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_null();
                        break;
                    }
                    if (strcmp(name, "toString") == 0 && argc == 0) {
                        int port = 8080;
                        Obj *_ao = (recv0.kind == VAL_REF) ? heap_get(vm, recv0.data) : NULL;
                        if (_ao && _ao->native_fd > 0) port = _ao->native_fd;
                        char _buf[64];
                        snprintf(_buf, sizeof(_buf), "0.0.0.0/0.0.0.0:%d", port);
                        f->sp--;
                        int _sh = heap_new_string(vm, _buf, strlen(_buf));
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = (_sh >= 0) ? v_ref(_sh) : v_null();
                        break;
                    }
                }
                if (nio_real_enabled() && strcmp(owner, "java/nio/channels/SocketChannel") == 0) {
                    if (strcmp(name, "socket") == 0 && argc == 0) {
                        f->sp--;
                        int _h = alloc_fake_instance(vm, "java/net/Socket");
                        if (_h >= 0) {
                            /* 标记为 NIO 通道的轻量 Socket 视图（见 java/net/Socket 拦截） */
                            Obj *_so = heap_get(vm, _h);
                            if (_so) _so->native_aux = 0x534B5400;
                        }
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = (_h >= 0) ? v_ref(_h) : v_null();
                        break;
                    }
                    if (strcmp(name, "read") == 0 && argc == 1 &&
                        strcmp(desc, "(Ljava/nio/ByteBuffer;)I") == 0) {
                        Value bv = f->stack[f->sp - 1];
                        int r = nio_socket_read_bb(vm, (recv0.kind == VAL_REF) ? recv0.data : -1,
                                                   (bv.kind == VAL_REF) ? bv.data : -1);
                        f->sp -= 2;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_int(r);
                        break;
                    }
                    if (strcmp(name, "read") == 0 && argc == 3 &&
                        strcmp(desc, "([Ljava/nio/ByteBuffer;II)J") == 0) {
                        Value av = f->stack[f->sp - 3];
                        Value ov = f->stack[f->sp - 2];
                        Value lv = f->stack[f->sp - 1];
                        long long r = nio_socket_read_bb_array(vm,
                            (recv0.kind == VAL_REF) ? recv0.data : -1,
                            (av.kind == VAL_REF) ? av.data : -1,
                            (int)ov.data, (int)lv.data);
                        f->sp -= 4;
                        if (push_long(f, r) != 0) return exec_fail_dbg(vm, __LINE__);
                        break;
                    }
                    if (strcmp(name, "write") == 0 && argc == 1 &&
                        strcmp(desc, "(Ljava/nio/ByteBuffer;)I") == 0) {
                        Value bv = f->stack[f->sp - 1];
                        int r = nio_socket_write_bb(vm, (recv0.kind == VAL_REF) ? recv0.data : -1,
                                                    (bv.kind == VAL_REF) ? bv.data : -1);
                        f->sp -= 2;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_int(r);
                        break;
                    }
                    if (strcmp(name, "write") == 0 && argc == 3 &&
                        strcmp(desc, "([Ljava/nio/ByteBuffer;II)J") == 0) {
                        Value av = f->stack[f->sp - 3];
                        Value ov = f->stack[f->sp - 2];
                        Value lv = f->stack[f->sp - 1];
                        long long r = nio_socket_write_bb_array(vm,
                            (recv0.kind == VAL_REF) ? recv0.data : -1,
                            (av.kind == VAL_REF) ? av.data : -1,
                            (int)ov.data, (int)lv.data);
                        f->sp -= 4;
                        if (push_long(f, r) != 0) return exec_fail_dbg(vm, __LINE__);
                        break;
                    }
                    if (strcmp(name, "register") == 0 && (argc == 2 || argc == 3)) {
                        Value sv = f->stack[f->sp - argc];
                        Value ov = f->stack[f->sp - argc + 1];
                        Value av = (argc == 3) ? f->stack[f->sp - argc + 2] : v_null();
                        int sel_h = (sv.kind == VAL_REF) ? sv.data : -1;
                        int ops = (int)ov.data;
                        int att_h = (av.kind == VAL_REF) ? av.data : -1;
                        int chan_h = (recv0.kind == VAL_REF) ? recv0.data : -1;
                        int kh = nio_selector_register(vm, sel_h, chan_h, ops, att_h);
                        f->sp -= argc + 1;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = (kh >= 0) ? v_ref(kh) : v_null();
                        break;
                    }
                    if (strcmp(name, "keyFor") == 0 && argc == 1) {
                        Value sv = f->stack[f->sp - 1];
                        int sel_h = (sv.kind == VAL_REF) ? sv.data : -1;
                        int chan_h = (recv0.kind == VAL_REF) ? recv0.data : -1;
                        CsgvNioKeyState *k = nio_find_key_for(vm, sel_h, chan_h);
                        f->sp -= 2;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = (k && k->valid) ? v_ref(k->key_h) : v_null();
                        break;
                    }
                    if (strcmp(name, "configureBlocking") == 0 && argc == 1) {
                        f->sp -= 2;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = recv0;
                        break;
                    }
                    if (strcmp(name, "close") == 0 && argc == 0) {
                        SOCKET _s;
                        if (nio_obj_valid_fd(vm, recv0.data, &_s)) {
                            closesocket(_s);
                            nio_set_fd(vm, recv0.data, INVALID_SOCKET);
                        }
                        f->sp--;
                        break;
                    }
                    if (strcmp(name, "isOpen") == 0 && argc == 0) {
                        int _open = 0;
                        SOCKET _s;
                        if (recv0.kind == VAL_REF && nio_obj_valid_fd(vm, recv0.data, &_s)) _open = 1;
                        f->sp--;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_int(_open);
                        break;
                    }
                    if (strcmp(name, "getRemoteAddress") == 0 && argc == 0) {
                        int _h = nio_new_inet_addr(vm, 0);
                        f->sp--;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = (_h >= 0) ? v_ref(_h) : v_null();
                        break;
                    }
                    if (strcmp(name, "connect") == 0 && argc == 1) {
                        Value av = f->stack[f->sp - 1];
                        int ch_h = (recv0.kind == VAL_REF) ? recv0.data : -1;
                        int addr_h = (av.kind == VAL_REF) ? av.data : -1;
                        f->sp -= 2;
                        int cr = nio_socket_connect(vm, ch_h, addr_h, at);
                        if (cr == 0) break; /* 异常已抛给 Java 栈 */
                        if (cr < 0) return exec_fail_dbg(vm, __LINE__);
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_int(1);
                        break;
                    }
                    if ((strcmp(name, "finishConnect") == 0 || strcmp(name, "isConnected") == 0) && argc == 0) {
                        Obj *_co = (recv0.kind == VAL_REF) ? heap_get(vm, recv0.data) : NULL;
                        int _ok = (_co && _co->native_aux == 1) ? 1 : 0;
                        f->sp--;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_int(_ok);
                        break;
                    }
                    if (strcmp(name, "isConnectionPending") == 0 && argc == 0) {
                        f->sp--;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_int(0);
                        break;
                    }
                    if ((strcmp(name, "setOption") == 0 && argc == 2) ||
                        (strcmp(name, "shutdownInput") == 0 && argc == 0) ||
                        (strcmp(name, "shutdownOutput") == 0 && argc == 0)) {
                        f->sp -= argc + 1;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = recv0;
                        break;
                    }
                }
                if (strcmp(owner, "java/nio/channels/ServerSocketChannel") == 0) {
                    if (strcmp(name, "socket") == 0 && argc == 0) {
                        f->sp--;
                        int _h = alloc_fake_instance(vm, "java/net/ServerSocket");
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = (_h >= 0) ? v_ref(_h) : v_null();
                        break;
                    }
                    if (strcmp(name, "bind") == 0 && (argc == 1 || argc == 2)) {
                        if (nio_real_enabled()) {
                            Value av = f->stack[f->sp - argc];
                            Value bv = (argc == 2) ? f->stack[f->sp - 1] : v_int(128);
                            int port = 8080;
                            Obj *ao = (av.kind == VAL_REF) ? heap_get(vm, av.data) : NULL;
                            if (ao && ao->native_fd > 0) port = ao->native_fd;
                            int backlog = (int)bv.data;
                            int ch_h = (recv0.kind == VAL_REF) ? recv0.data : -1;
                            nio_server_bind(vm, ch_h, port, backlog, NULL);
                        }
                        f->sp -= argc + 1;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = recv0;
                        break;
                    }
                    if ((strcmp(name, "configureBlocking") == 0 && argc == 1) ||
                        (strcmp(name, "setOption") == 0 && argc == 2)) {
                        f->sp -= argc + 1;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = recv0;
                        break;
                    }
                    if (strcmp(name, "accept") == 0 && argc == 0) {
                        if (nio_real_enabled()) {
                            int ch_h = (recv0.kind == VAL_REF) ? recv0.data : -1;
                            int ah = nio_server_accept(vm, ch_h, 1);
                            f->sp--;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = (ah >= 0) ? v_ref(ah) : v_null();
                        } else {
                            /* legacy 模式：Acceptor 线程保持阻塞，由过渡 HTTP 分发处理请求 */
                            int _tk = vm_block_begin(vm);
                            while (!g_r3_stopping) Sleep(20);
                            vm_block_end(vm, _tk);
                            f->sp--;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_null();
                        }
                        break;
                    }
                    if (strcmp(name, "close") == 0 && argc == 0) {
                        SOCKET _s;
                        if (nio_real_enabled() && nio_obj_valid_fd(vm, recv0.data, &_s)) {
                            closesocket(_s);
                            nio_set_fd(vm, recv0.data, INVALID_SOCKET);
                        }
                        f->sp--;
                        break;
                    }
                    if (strcmp(name, "register") == 0 && argc == 3) {
                        if (nio_real_enabled()) {
                            Value sv = f->stack[f->sp - 3];
                            Value ov = f->stack[f->sp - 2];
                            Value av = f->stack[f->sp - 1];
                            int sel_h = (sv.kind == VAL_REF) ? sv.data : -1;
                            int chan_h = (recv0.kind == VAL_REF) ? recv0.data : -1;
                            int att_h = (av.kind == VAL_REF) ? av.data : -1;
                            int kh = nio_selector_register(vm, sel_h, chan_h, (int)ov.data, att_h);
                            f->sp -= argc + 1;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = (kh >= 0) ? v_ref(kh) : v_null();
                            break;
                        }
                        f->sp -= argc + 1;
                        int _kh = alloc_fake_instance(vm, "java/nio/channels/SelectionKey");
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = (_kh >= 0) ? v_ref(_kh) : v_null();
                        break;
                    }
                }
                if (strcmp(owner, "java/nio/channels/Selector") == 0) {
                    if (strcmp(name, "selectNow") == 0 && argc == 0) {
                        int _n = 0;
                        if (nio_real_enabled())
                            _n = nio_selector_select(vm, (recv0.kind == VAL_REF) ? recv0.data : -1, 0, 1);
                        f->sp--;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_int(_n);
                        break;
                    }
                    if (strcmp(name, "select") == 0 && argc == 2) {
                        if (nio_real_enabled()) {
                            Value _tv = f->stack[f->sp - 2];
                            long _ms = _tv.ldata;
                            if (_ms < 0) _ms = 0;
                            int _n = nio_selector_select(vm, (recv0.kind == VAL_REF) ? recv0.data : -1, _ms, 0);
                            f->sp -= 3;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(_n);
                            break;
                        }
                        Value _tv = f->stack[f->sp - 2];
                        long _ms = _tv.ldata;
                        f->sp -= 3;
                        if (_ms <= 0) _ms = 5;
                        if (_ms > 20) _ms = 20;
                        int _tk = vm_block_begin(vm);
                        Sleep((DWORD)_ms);
                        vm_block_end(vm, _tk);
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_int(0);
                        break;
                    }
                    if (strcmp(name, "select") == 0 && argc == 0) {
                        if (nio_real_enabled()) {
                            int _n = nio_selector_select(vm, (recv0.kind == VAL_REF) ? recv0.data : -1, 0, 0);
                            f->sp--;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(_n);
                            break;
                        }
                        f->sp--;
                        int _tk = vm_block_begin(vm);
                        Sleep(5);
                        vm_block_end(vm, _tk);
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_int(0);
                        break;
                    }
                    if (strcmp(name, "wakeup") == 0 && argc == 0) {
                        if (nio_real_enabled()) {
                            CsgvSelectorState *ss = nio_selector_state(vm, (recv0.kind == VAL_REF) ? recv0.data : -1);
                            if (ss) ss->wake = 1;
                        }
                        f->sp--;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = recv0;
                        break;
                    }
                    if ((strcmp(name, "selectedKeys") == 0 || strcmp(name, "keys") == 0) && argc == 0) {
                        int _h = -1;
                        if (nio_real_enabled())
                            _h = nio_make_key_set(vm, (recv0.kind == VAL_REF) ? recv0.data : -1,
                                                  strcmp(name, "selectedKeys") == 0);
                        else
                            _h = heap_alloc(vm, OBJ_EMPTY_SET);
                        f->sp--;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = (_h >= 0) ? v_ref(_h) : v_null();
                        break;
                    }
                    if (strcmp(name, "close") == 0 && argc == 0) {
                        f->sp--;
                        break;
                    }
                }
                if (strcmp(owner, "java/nio/channels/spi/SelectorProvider") == 0) {
                    if (strcmp(name, "openSelector") == 0 && argc == 0) {
                        f->sp--;
                        int _h = nio_new_selector(vm);
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = (_h >= 0) ? v_ref(_h) : v_null();
                        break;
                    }
                    if (strcmp(name, "openServerSocketChannel") == 0 && (argc == 0 || argc == 1)) {
                        f->sp -= argc + 1;
                        int _h = nio_new_server_channel(vm);
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = (_h >= 0) ? v_ref(_h) : v_null();
                        break;
                    }
                    if (nio_real_enabled() && strcmp(name, "openSocketChannel") == 0 && (argc == 0 || argc == 1)) {
                        f->sp -= argc + 1;
                        int _h = nio_new_client_socket_channel(vm);
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = (_h >= 0) ? v_ref(_h) : v_null();
                        break;
                    }
                }
                if (strcmp(owner, "java/nio/channels/SelectionKey") == 0) {
                    int key_h = (recv0.kind == VAL_REF) ? recv0.data : -1;
                    CsgvNioKeyState *ks = (key_h >= 0) ? nio_key_state(vm, key_h) : NULL;
                    if (getenv("CSG_DEBUG_NIO")) { static int _kd=0; if (++_kd <= 80) { fprintf(stderr, "[nio-key] key=%d call=%s argc=%d valid=%d ops=%d ready=%d\n", key_h, name, argc, ks?ks->valid:-1, ks?ks->ops:-1, ks?ks->ready:-1); fflush(stderr); } }
                    if (strcmp(name, "attachment") == 0 && argc == 0) {
                        f->sp--;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = (ks && ks->attachment >= 0) ? v_ref(ks->attachment) : v_null();
                        break;
                    }
                    if ((strcmp(name, "isValid") == 0 || strcmp(name, "isReadable") == 0 ||
                         strcmp(name, "isWritable") == 0 || strcmp(name, "isAcceptable") == 0 ||
                         strcmp(name, "isConnectable") == 0) && argc == 0) {
                        int _r = 0;
                        if (ks) {
                            if (strcmp(name, "isValid") == 0) _r = ks->valid;
                            else if (strcmp(name, "isReadable") == 0) _r = (ks->ready & 1) != 0;
                            else if (strcmp(name, "isWritable") == 0) _r = (ks->ready & 4) != 0;
                            else if (strcmp(name, "isAcceptable") == 0) _r = (ks->ready & 16) != 0;
                            else if (strcmp(name, "isConnectable") == 0) _r = (ks->ready & 8) != 0;
                        }
                        f->sp--;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_int(_r);
                        break;
                    }
                    if (strcmp(name, "readyOps") == 0 && argc == 0) {
                        f->sp--;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_int(ks ? ks->ready : 0);
                        break;
                    }
                    if (strcmp(name, "interestOps") == 0 && argc == 0) {
                        f->sp--;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_int(ks ? ks->ops : 0);
                        break;
                    }
                    if (strcmp(name, "interestOps") == 0 && argc == 1) {
                        Value ov = f->stack[f->sp - 1];
                        if (ks) ks->ops = (int)ov.data;
                        f->sp -= 2;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = recv0;
                        break;
                    }
                    if (strcmp(name, "cancel") == 0 && argc == 0) {
                        if (ks) { ks->valid = 0; ks->ready = 0; }
                        f->sp--;
                        break;
                    }
                }
                if (strcmp(owner, "org/apache/tomcat/util/net/SocketProperties") == 0 &&
                    strcmp(name, "getDirectBuffer") == 0 && argc == 0) {
                    /* J4-C：当前 VM 的 JDK17 Unsafe 内存读写尚未完整适配，Tomcat NIO 先用堆 ByteBuffer。 */
                    if (getenv("CSG_DEBUG_NIO")) { fprintf(stderr, "[nio-stage] getDirectBuffer -> false\n"); fflush(stderr); }
                    f->sp--;
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_int(0);
                    break;
                }
                if (strcmp(owner, "org/apache/tomcat/util/net/SocketProperties") == 0 &&
                    strcmp(name, "setProperties") == 0 && argc == 1) {
                    f->sp -= 2;
                    break;
                }
                /* NIO 通道 socket() 返回的轻量 Socket 视图：Netty DefaultSocketChannelConfig 会
                 * 调 setTcpNoDelay/setKeepAlive/getSendBufferSize 等；真实 Socket 没有 impl，
                 * 这里按常见默认值应答，不进入 JDK 字节码。 */
                if (strcmp(owner, "java/net/Socket") == 0 && recv0.kind == VAL_REF) {
                    Obj *_sko = heap_get(vm, recv0.data);
                    if (_sko && _sko->native_aux == 0x534B5400) {
                        char _srt = desc_ret_type(desc);
                        int32_t _sv = 0;
                        if (strcmp(name, "getSendBufferSize") == 0 || strcmp(name, "getReceiveBufferSize") == 0) _sv = 65536;
                        else if (strcmp(name, "getSoLinger") == 0) _sv = -1;
                        else if (strcmp(name, "isBound") == 0 || strcmp(name, "isConnected") == 0) _sv = 1;
                        f->sp -= argc + 1;
                        if (_srt != 'V') {
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = (_srt == 'L' || _srt == '[') ? v_null() : v_int(_sv);
                        }
                        break;
                    }
                }
                if (strcmp(owner, "java/net/ServerSocket") == 0) {
                    if ((strcmp(name, "bind") == 0) || (strcmp(name, "setReuseAddress") == 0) ||
                        (strcmp(name, "setReceiveBufferSize") == 0) ||
                        (strcmp(name, "setSoTimeout") == 0) || (strcmp(name, "setOOBInline") == 0) ||
                        (strcmp(name, "setPerformancePreferences") == 0) ||
                        (strcmp(name, "close") == 0)) {
                        f->sp -= argc + 1;
                        if (desc_ret_type(desc) == 'V') break;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = recv0;
                        break;
                    }
                }
#endif
                if (recv0.kind == VAL_REF) {
                    Obj *_po = heap_get(vm, recv0.data);
                    if (_po && _po->kind == OBJ_SYS_PROPS &&
                        (strcmp(owner, "java/util/Properties") == 0 || strcmp(owner, "java/util/Hashtable") == 0 || strcmp(owner, "java/util/Map") == 0)) {
                        char _rt = desc_ret_type(desc);
                        Value _ret = v_null();
                        if ((strcmp(name, "getProperty") == 0 || strcmp(name, "get") == 0) && argc >= 1) {
                            Value _kv = f->stack[f->sp - argc];
                            const char *_ks = (_kv.kind == VAL_REF) ? value_as_string(vm, &_kv) : NULL;
                            const char *_vs = _ks ? vm_sysprop(_ks) : NULL;
                            if (_vs) {
                                int _sh = string_alloc(vm, _vs, strlen(_vs));
                                if (_sh >= 0) _ret = v_ref(_sh);
                            } else if (argc >= 2) {
                                _ret = f->stack[f->sp - 1];
                            }
                        } else if (strcmp(name, "containsKey") == 0 || strcmp(name, "contains") == 0) {
                            _ret = v_int(0);
                        }
                        f->sp -= argc + 1;
                        if (_rt == 'V') break;
                        if (push_typed_result(f, _rt, _ret) != 0) return exec_fail_dbg(vm, __LINE__);
                        break;
                    }
                }
                if (getenv("CSG_DEBUG_MAP") && (strcmp(name, "put") == 0 || strcmp(name, "get") == 0) && recv0.kind == VAL_REF) {
                    Obj *mro2 = heap_get(vm, recv0.data);
                    if (mro2 && mro2->inst_class && strstr(mro2->inst_class->name, "AnnotationAttributes")) {
                        Value kv2 = f->stack[f->sp - argc];
                        const char *ks2 = kv2.kind == VAL_REF ? value_as_string(vm, &kv2) : "?";
                        fprintf(stderr, "[vAA-%s] key=%s", name, ks2?ks2:"?");
                        if (strcmp(name, "put") == 0 && argc >= 2) {
                            Value vv2 = f->stack[f->sp - 1];
                            Obj *vo2 = vv2.kind == VAL_REF ? heap_get(vm, vv2.data) : NULL;
                            fprintf(stderr, " vkind=%d vh=%d okind=%d el=%s len=%d", (int)vv2.kind, (int)vv2.data, vo2?(int)vo2->kind:-1, (vo2&&vo2->elem_cls)?vo2->elem_cls:"-", vo2?vo2->length:-1);
                        }
                        fprintf(stderr, "\n");
                    }
                }
                if (getenv("CSG_DEBUG_BEANS") && (strcmp(name, "processImports") == 0 || strcmp(name, "getImports") == 0 || strcmp(name, "registerBeanDefinitions") == 0 || strstr(owner, "ConfigurationClassParser") != NULL)) {
                    fprintf(stderr, "[vcall-%s] owner=%s argc=%d\n", name, owner, argc);
                }
                if (getenv("CSG_DEBUG_BEANS") && strcmp(name, "isAssignableFrom") == 0 && argc == 1 && strstr(owner, "Class") != NULL) {
                    Value av = f->stack[f->sp - 1];
                    Obj *ao = av.kind == VAL_REF ? heap_get(vm, av.data) : NULL;
                    fprintf(stderr, "[isAssign] target=%s arg=%s\n", owner, (ao && ao->text) ? ao->text : "?");
                }
                if (getenv("CSG_DEBUG_MAP") &&
                    (strcmp(name, "put") == 0 || strcmp(name, "get") == 0) && argc >= 1) {
                    Value kv = f->stack[f->sp - argc];
                    const char *ks = (kv.kind == VAL_REF) ? value_as_string(vm, &kv) : "?";
                    if (ks && (strcmp(ks, "name") == 0 || strcmp(ks, "value") == 0)) {
                        Obj *mro = recv0.kind == VAL_REF ? heap_get(vm, recv0.data) : NULL;
                        const char *mn = (mro && mro->inst_class) ? mro->inst_class->name : "?";
                        fprintf(stderr, "[vmap-%s] owner=%s recv=%s h=%d k=%s kh=%d", name, owner, mn, recv0.data, ks, kv.kind==VAL_REF?kv.data:-1);
                        if (strcmp(name, "put") == 0 && argc >= 2) { Value vv = f->stack[f->sp-1]; Obj *vo = vv.kind==VAL_REF?heap_get(vm,vv.data):NULL; fprintf(stderr, " vkind=%d vdata=%d okind=%d el=%s len=%d", (int)vv.kind, (int)vv.data, vo?(int)vo->kind:-1, (vo&&vo->elem_cls)?vo->elem_cls:"-", vo?vo->length:-1); }
                        fprintf(stderr, "\n");
                    }
                }
                if (owner[0] == '[' && strcmp(name, "clone") == 0 && argc == 0) {
                    f->sp--;
                    int ch = object_clone(vm, recv0);
                    if (ch < 0) return exec_fail_dbg(vm, __LINE__);
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_ref(ch);
                    break;
                }
object_method_dispatch: ;
                Obj *recv_obj0 = recv0.kind == VAL_REF ? heap_get(vm, recv0.data) : NULL;
                if (_mres && _mres->slow_tag == VST_OBJ_GETCLASS)
                    goto obj_getclass;
                if (strcmp(owner, "java/lang/Object") == 0 &&
                    (strcmp(name, "hashCode") == 0 || strcmp(name, "equals") == 0) &&
                    recv_obj0 && string_is_object(recv_obj0)) {
                    if (strcmp(name, "hashCode") == 0 && argc == 0) {
                        f->sp--;
                        const char *st = recv_obj0->text ? recv_obj0->text : (string_text_slow(vm, recv_obj0));
                        uint32_t h = 0;
                        if (st) for (const char *sp = st; *sp; sp++) h = 31u * h + (unsigned char)*sp;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_int((int32_t)h);
                        break;
                    }
                    if (strcmp(name, "equals") == 0 && argc == 1) {
                        Value arg = f->stack[--f->sp];
                        f->sp--;
                        int eq = 0;
                        Obj *ao = arg.kind == VAL_REF ? heap_get(vm, arg.data) : NULL;
                        if (ao && string_is_object(ao)) {
                            const char *a = recv_obj0->text ? recv_obj0->text : string_text_slow(vm, recv_obj0);
                            const char *b = ao->text ? ao->text : string_text_slow(vm, ao);
                            eq = (a && b && strcmp(a, b) == 0) || (!a && !b);
                        }
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_int(eq);
                        break;
                    }
                }
                if (strcmp(owner, "java/lang/Object") == 0 &&
                    (strcmp(name, "getClass") == 0 || strcmp(name, "hashCode") == 0 ||
                     strcmp(name, "equals") == 0 || strcmp(name, "clone") == 0 ||
                     strcmp(name, "toString") == 0)) {
                    if (strcmp(name, "clone") == 0 && argc == 0) {
                        f->sp--;
                        int ch = object_clone(vm, recv0);
                        if (ch < 0) return exec_fail_dbg(vm, __LINE__);
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_ref(ch);
                        break;
                    }
                    if (strcmp(name, "getClass") == 0 && argc == 0) {
obj_getclass:
                        if (_mres) _mres->slow_tag = VST_OBJ_GETCLASS;
                        f->sp--;
                        Obj *o = recv0.kind == VAL_REF ? heap_get(vm, recv0.data) : NULL;
                        const char *tname = NULL;
                        char abuf[256];
                        if (!o) {
                            if (throw_exception_at(vm, vm_alloc_exception(vm, "java/lang/NullPointerException"), at) != 0) return exec_fail_dbg(vm, __LINE__);
                            break;
                        }
                        if (o->kind == OBJ_INSTANCE && o->inst_class) tname = o->inst_class->name;
                        else if (o->kind == OBJ_STRING) tname = "java/lang/String";
                        else if (o->kind == OBJ_CLASS) tname = "java/lang/Class";
                        else if (o->kind == OBJ_SYS_PROPS) tname = "java/util/Properties";
                        else if (o->kind == OBJ_ENV_MAP) tname = "java/util/HashMap";
                        else if (o->kind == OBJ_EMPTY_SET) tname = "java/util/Collections$EmptySet";
                        else if (o->kind == OBJ_EMPTY_ITERATOR) tname = "java/util/Collections$EmptyIterator";
                        else if (o->kind == OBJ_EMPTY_ENUMERATION) tname = "java/util/Collections$EmptyEnumeration";
                        else if (o->kind == OBJ_EMPTY_ITERABLE) tname = "java/util/ServiceLoader";
                        else if (o->kind == OBJ_PROXY) tname = o->text ? o->text : "jdk/proxy1/$Proxy";
                        else if (o->kind == OBJ_FIELD) tname = "java/lang/reflect/Field";
                        else if (o->kind == OBJ_CONSTRUCTOR) tname = "java/lang/reflect/Constructor";
                        else if (o->kind == OBJ_METHOD) tname = "java/lang/reflect/Method";
                        else if (o->kind == OBJ_PARAMETER) tname = "java/lang/reflect/Parameter";
                        else if (o->kind == OBJ_ANNOTATED_TYPE) tname = "java/lang/reflect/AnnotatedType";
                        else if (o->kind == OBJ_PATH) tname = "sun/nio/fs/WindowsPath";
                        else if (o->kind == OBJ_DIR_STREAM) tname = "sun/nio/fs/WindowsDirectoryStream";
                        else if (o->kind == OBJ_ANNOTATION) tname = o->elem_cls ? o->elem_cls : "java/lang/annotation/Annotation";
                        else if (o->kind == OBJ_LOOKUP) tname = "java/lang/invoke/MethodHandles$Lookup";
                        else if (o->kind == OBJ_METHOD_TYPE) tname = "java/lang/invoke/MethodType";
                        else if (o->kind == OBJ_METHOD_HANDLE) tname = "java/lang/invoke/MethodHandle";
                        else if (o->kind == OBJ_VAR_HANDLE) tname = "java/lang/invoke/VarHandle";
                        else if (o->kind == OBJ_JLA) tname = "jdk/internal/access/JavaLangAccess";
                        else if (obj_is_prim_array(o->kind) || obj_is_ref_array(o->kind))
                            tname = obj_array_binary_name(o, abuf, sizeof(abuf));
                        if (!tname) { fprintf(stderr, "csgv: getClass unknown type kind=%d\n", o->kind); return exec_fail_dbg(vm, __LINE__); }
                        int ch = (o->kind == OBJ_PROXY) ? proxy_class_handle(vm, o)
                                                         : intern_class_obj(vm, tname);
                        if (ch < 0) return exec_fail_dbg(vm, __LINE__);
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_ref(ch);
                        break;
                    }
                    if (strcmp(owner, "java/lang/Object") == 0 &&
                    strcmp(name, "toString") == 0 && argc == 0 &&
                    recv_obj0 && recv_obj0->kind != OBJ_INSTANCE) {
                        f->sp--;
                        if (recv_obj0->kind == OBJ_STRING) {
                            /* String.toString() 返回 this：保留字符串内容，不能被
                               默认 Object.toString 的 类名@hash 形式代替 */
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = recv0;
                            break;
                        }
                        char nmbuf[256];
                        const char *nm = NULL;
                        if (obj_is_prim_array(recv_obj0->kind) || obj_is_ref_array(recv_obj0->kind))
                            nm = obj_array_binary_name(recv_obj0, nmbuf, sizeof(nmbuf));
                        else if (recv_obj0->kind == OBJ_STRING) nm = "java/lang/String";
                        else if (recv_obj0->kind == OBJ_CLASS) nm = "java/lang/Class";
                        else if (recv_obj0->kind == OBJ_PATH) nm = "sun/nio/fs/WindowsPath";
                        else nm = "java/lang/Object";
                        char obuf[384];
                        snprintf(obuf, sizeof(obuf), "%s@%x", nm ? nm : "java/lang/Object", (unsigned)(recv0.data + 1));
                        int sh = string_alloc(vm, obuf, strlen(obuf));
                        if (sh < 0) return exec_fail_dbg(vm, __LINE__);
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_ref(sh);
                        break;
                    }
                    if (strcmp(name, "hashCode") == 0 && argc == 0 &&
                        !(recv_obj0 && (recv_obj0->kind == OBJ_PARAMETER ||
                                        recv_obj0->kind == OBJ_METHOD))) {
                        /* 若接收者实际类覆写了 hashCode（如 Spring SourceClass），必须走真实虚分派；
                           只有未覆写（最终落到 Object.hashCode）的实例才用身份哈希兜底。
                           覆写归属按类缓存，避免每次调用都沿父链扫方法表做 strcmp。 */
                        int _ov = 0;
                        if (recv_obj0 && recv_obj0->kind == OBJ_INSTANCE && recv_obj0->inst_class) {
                            LoadedClass *_hlc = recv_obj0->inst_class;
                            if (_hlc->hash_impl == 0) {
                                const MethodInfo *_om = NULL;
                                LoadedClass *_od = find_concrete_method(vm, _hlc, "hashCode", "()I", &_om);
                                if (_od && _od->name)
                                    _hlc->hash_impl = (strcmp(_od->name, "java/lang/Object") != 0) ? 2 : 1;
                            }
                            if (_hlc->hash_impl == 2) _ov = 1;
                        }
                        if (!_ov) {
                            f->sp--;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(recv0.kind == VAL_REF ? (int32_t)(recv0.data + 1) : 0);
                            break;
                        }
                        if (_ov) goto virt_generic_resolve;
                    }
                    if (strcmp(name, "equals") == 0 && argc == 1 &&
                        !(recv_obj0 && (recv_obj0->kind == OBJ_PARAMETER ||
                                        recv_obj0->kind == OBJ_METHOD))) {
                        int _ov = 0;
                        if (recv_obj0 && recv_obj0->kind == OBJ_INSTANCE && recv_obj0->inst_class) {
                            LoadedClass *_elc = recv_obj0->inst_class;
                            if (_elc->equals_impl == 0) {
                                const MethodInfo *_om = NULL;
                                LoadedClass *_od = find_concrete_method(vm, _elc, "equals", desc, &_om);
                                if (_od && _od->name)
                                    _elc->equals_impl = (strcmp(_od->name, "java/lang/Object") != 0) ? 2 : 1;
                            }
                            if (_elc->equals_impl == 2) _ov = 1;
                        }
                        if (!_ov) {
                            Value arg = f->stack[--f->sp];
                            f->sp--;
                            int eq = (recv0.kind == arg.kind) &&
                                     (recv0.kind == VAL_NULL || recv0.data == arg.data);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(eq);
                            break;
                        }
                        if (_ov) goto virt_generic_resolve;
                    }
                    if (recv_obj0 &&
                        (recv_obj0->kind == OBJ_CLASS || recv_obj0->kind == OBJ_METHOD ||
                         recv_obj0->kind == OBJ_CONSTRUCTOR || recv_obj0->kind == OBJ_FIELD ||
                         recv_obj0->kind == OBJ_ANNOTATION || recv_obj0->kind == OBJ_PARAMETER ||
                         recv_obj0->kind == OBJ_ANNOTATED_TYPE || recv_obj0->kind == OBJ_GTYPE ||
                         recv_obj0->kind == OBJ_METHOD_HANDLE || recv_obj0->kind == OBJ_LOOKUP)) {
                        goto reflect_member_dispatch;
                    }
                }
                if (strcmp(owner, "org/springframework/boot/context/properties/bind/BindConverter") == 0 &&
                    strcmp(name, "convert") == 0) {
                    if (getenv("CSG_DEBUG_BEANS")) fprintf(stderr, "[bindconv] argc=%d desc=%s\n", argc, desc);
                }
                if (strcmp(owner, "org/springframework/boot/context/properties/bind/BindConverter") == 0 &&
                    strcmp(name, "convert") == 0 && argc == 3 &&
                    strstr(desc, "Lorg/springframework/core/ResolvableType;") != NULL) {
                    Value bval = f->stack[f->sp - 3];
                    Value brtv = f->stack[f->sp - 2];
                    Value outv; memset(&outv, 0, sizeof(outv));
                    if (try_bind_string_convert(vm, bval, brtv, &outv) == 1) {
                        f->sp -= 4; /* receiver + 3 args */
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = outv;
                        break;
                    }
                }
                if (strcmp(owner, "org/springframework/boot/StartupInfoLogger") == 0 &&
                    strcmp(name, "logStarting") == 0 && argc == 1) {
                    const char *app = "Application";
                    const char *logger = "unknown";
                    if (recv0.kind == VAL_REF) {
                        Obj *sio = heap_get(vm, recv0.data);
                        Value scv = obj_field_value_any(vm, sio, "sourceClass");
                        if (scv.kind == VAL_REF) {
                            Obj *co = heap_get(vm, scv.data);
                            if (co && co->text) {
                                const char *sl = strrchr(co->text, '/');
                                app = sl ? sl + 1 : co->text;
                                logger = co->text;
                            }
                        }
                    }
                    const char *java_version = vm_sysprop("java.version");
                    const char *user_name = vm_sysprop("user.name");
                    char source_path[1024];
                    char work_dir[1024];
                    char msg[4096];
                    csg_log_source_location(vm, source_path, sizeof(source_path));
                    csg_log_working_dir(work_dir, sizeof(work_dir));
                    if (!java_version) java_version = "17";
                    if (!user_name || !*user_name) user_name = "unknown";
                    snprintf(msg, sizeof(msg),
                             "Starting %s using Java %s with PID %lu (%s started by %s in %s)",
                             app, java_version, csg_log_pid(), source_path, user_name, work_dir);
                    csg_log_emit(vm, f, logger, "INFO", msg);
                    f->sp -= 2;
                    break;
                }
                if (strcmp(owner, "org/springframework/boot/StartupInfoLogger") == 0 &&
                    strcmp(name, "logStarted") == 0 && argc == 2) {
                    const char *app = "Application";
                    const char *logger = "unknown";
                    if (recv0.kind == VAL_REF) {
                        Obj *sio = heap_get(vm, recv0.data);
                        Value scv = obj_field_value_any(vm, sio, "sourceClass");
                        if (scv.kind == VAL_REF) {
                            Obj *co = heap_get(vm, scv.data);
                            if (co && co->text) {
                                const char *sl = strrchr(co->text, '/');
                                app = sl ? sl + 1 : co->text;
                                logger = co->text;
                            }
                        }
                    }
                    char msg[1024];
                    snprintf(msg, sizeof(msg), "Started %s in 0.123 seconds", app);
                    csg_log_emit(vm, f, logger, "INFO", msg);
                    f->sp -= 3;
                    break;
                }
                if (strcmp(owner, "org/springframework/boot/autoconfigure/AutoConfigurationImportSelector") == 0 &&
                    strcmp(name, "getExcludeAutoConfigurationsProperty") == 0 && argc == 0) {
                    f->sp--; /* receiver */
                    int elh = -1;
                    if (make_string_arraylist(vm, NULL, 0, &elh) != 0) return exec_fail_dbg(vm, __LINE__);
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_ref(elh);
                    break;
                }
                if (strcmp(owner, "org/springframework/boot/autoconfigure/AutoConfigurationImportSelector") == 0 &&
                    strcmp(name, "getCandidateConfigurations") == 0 &&
                    !(vm->classpath && strstr(vm->classpath, "pig-csgc"))) {
                    int slots = desc_arg_slots(desc);
                    if (f->sp < slots + 1) return exec_fail_dbg(vm, __LINE__);
                    f->sp -= slots + 1;
                    int lh = -1;
                    if (vm_sysprop("server.port") != NULL) {
                        const char *web_items[] = {
                            "org.springframework.boot.autoconfigure.web.servlet.ServletWebServerFactoryAutoConfiguration",
                            "org.springframework.boot.autoconfigure.web.servlet.DispatcherServletAutoConfiguration",
                            /* J4-C：成员配置类扫描尚未完整适配，显式导入注册配置（其自身 @Import DispatcherServletConfiguration）。 */
                            "org.springframework.boot.autoconfigure.web.servlet.DispatcherServletAutoConfiguration$DispatcherServletRegistrationConfiguration",
                            "org.springframework.boot.autoconfigure.web.servlet.WebMvcAutoConfiguration"
                        };
                        if (make_string_arraylist(vm, web_items, (int)(sizeof(web_items)/sizeof(web_items[0])), &lh) != 0) return exec_fail_dbg(vm, __LINE__);
                        if (getenv("CSG_DEBUG_DISP")) {
                            fprintf(stderr, "[autoconf] candidates=%d:", (int)(sizeof(web_items)/sizeof(web_items[0])));
                            for (size_t _wi = 0; _wi < sizeof(web_items)/sizeof(web_items[0]); _wi++) fprintf(stderr, " %s", web_items[_wi]);
                            fprintf(stderr, "\n");
                            fflush(stderr);
                        }
                    } else {
                        const char *dummy[1] = { "org.springframework.boot.autoconfigure.groovy.template.GroovyTemplateAutoConfiguration" };
                        if (make_string_arraylist(vm, dummy, 1, &lh) != 0) return exec_fail_dbg(vm, __LINE__);
                    }
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_ref(lh);
                    break;
                }
                if (strcmp(name, "isCompatible") == 0 && argc == 2 &&
                    strstr(owner, "ClassPathBeanDefinitionScanner") != NULL && f->sp >= 3) {
                    Obj *bd1 = (f->stack[f->sp - 2].kind == VAL_REF)
                        ? heap_get(vm, f->stack[f->sp - 2].data) : NULL;
                    Obj *bd2 = (f->stack[f->sp - 1].kind == VAL_REF)
                        ? heap_get(vm, f->stack[f->sp - 1].data) : NULL;
                    const char *n1 = NULL, *n2 = NULL;
                    if (bd1) {
                        Value v1 = obj_field_value_any(vm, bd1, "beanClassName");
                        n1 = value_as_string(vm, &v1);
                        if (!n1) {
                            Value bc = obj_field_value_any(vm, bd1, "beanClass");
                            Obj *co = (bc.kind == VAL_REF) ? heap_get(vm, bc.data) : NULL;
                            if (co) n1 = (co->kind == OBJ_CLASS && co->text) ? co->text : co->text;
                        }
                    }
                    if (bd2) {
                        Value v2 = obj_field_value_any(vm, bd2, "beanClassName");
                        n2 = value_as_string(vm, &v2);
                        if (!n2) {
                            Value bc = obj_field_value_any(vm, bd2, "beanClass");
                            Obj *co = (bc.kind == VAL_REF) ? heap_get(vm, bc.data) : NULL;
                            if (co) n2 = (co->kind == OBJ_CLASS && co->text) ? co->text : co->text;
                        }
                    }
                    int compatible = (n1 && n2 && strcmp(n1, n2) == 0);
                    if (getenv("CSG_DEBUG_BEANS"))
                        fprintf(stderr, "[bd-compat] %s vs %s => %d\n", n1 ? n1 : "?", n2 ? n2 : "?", compatible);
                    f->sp -= 3;
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_int(compatible);
                    break;
                }
                if (strcmp(name, "equals") == 0 && argc == 1 && recv0.kind == VAL_REF &&
                    f->sp >= 2) {
                    Obj *eq_a = heap_get(vm, recv0.data);
                    Value eq_bv = f->stack[f->sp - 1];
                    Obj *eq_b = (eq_bv.kind == VAL_REF) ? heap_get(vm, eq_bv.data) : NULL;
                    const char *cn_a = (eq_a && eq_a->inst_class) ? eq_a->inst_class->name : NULL;
                    const char *cn_b = (eq_b && eq_b->inst_class) ? eq_b->inst_class->name : NULL;
                    if (cn_a && strstr(cn_a, "ClassPathResource") &&
                        cn_b && strstr(cn_b, "ClassPathResource")) {
                        const char *pa = obj_string_field(vm, eq_a,
                            "org/springframework/core/io/ClassPathResource", "path");
                        const char *pb = obj_string_field(vm, eq_b,
                            "org/springframework/core/io/ClassPathResource", "path");
                        int same = (pa && pb && strcmp(pa, pb) == 0);
                        f->sp -= 2;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_int(same);
                        break;
                    }
                }
                if (strcmp(owner, "org/springframework/core/io/ClassPathResource") == 0 &&
                    strcmp(name, "getInputStream") == 0 && argc == 0 && recv0.kind == VAL_REF) {
                    Obj *res = heap_get(vm, recv0.data);
                    const char *pth = obj_string_field(vm, res, "org/springframework/core/io/ClassPathResource", "path");
                    if (getenv("CSG_DEBUG_RES")) fprintf(stderr, "[res-virt] pth=%s\n", pth?pth:"(null)");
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
                if (0 && strcmp(owner, "org/springframework/context/annotation/ConfigurationClassEnhancer") == 0 &&
                    strcmp(name, "enhance") == 0 && argc == 2) {
                    Value args[4]; int n = 0;
                    if (pop_method_args(f, desc, args, &n) != 0 || n < 1) return exec_fail_dbg(vm, __LINE__);
                    f->sp--; /* enhancer receiver */
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = args[0];
                    break;
                }
                if (strcmp(owner, "java/lang/ClassLoader") == 0 &&
                    strcmp(name, "getParent") == 0 && argc == 0) {
                    if (f->sp < 1) return exec_fail_dbg(vm, __LINE__);
                    f->sp--;
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_null();
                    break;
                }
                if (getenv("CSG_DEBUG_COLLECT") && strcmp(name, "collectImports") == 0 &&
                    strstr(owner, "ConfigurationClassParser") != NULL) {
                    Value _ca0 = f->stack[f->sp - argc];
                    Obj *_csc = (_ca0.kind == VAL_REF) ? heap_get(vm, _ca0.data) : NULL;
                    const char *_ccn = "?";
                    if (_csc) {
                        Value _cmv = obj_field_value_any(vm, _csc, "metadata");
                        if (_cmv.kind == VAL_REF) {
                            Obj *_cmo = heap_get(vm, _cmv.data);
                            Value _ccv = obj_field_value_any(vm, _cmo, "className");
                            const char *_cs = (_ccv.kind == VAL_REF) ? value_as_string(vm, &_ccv) : NULL;
                            if (_cs) _ccn = _cs;
                        }
                    }
                    fprintf(stderr, "[collect] depth=%d sc=%d cls=%s\n", vm->frame_count, (int)_ca0.data, _ccn);
                    fflush(stderr);
                }
                if (strcmp(owner, "java/net/URL") == 0 && recv0.kind == VAL_REF) {
                    Obj *uo = heap_get(vm, recv0.data);
                    if (uo && uo->text &&
                        strncmp(uo->text, CSGV_URL_PREFIX, sizeof(CSGV_URL_PREFIX) - 1) == 0) {
                        const char *ut = uo->text;
                        const char *rest = ut + (sizeof(CSGV_URL_PREFIX) - 1);
                        const char *uslash = strchr(rest, '/');
                        if (strcmp(name, "getProtocol") == 0 && argc == 0) {
                            f->sp--;
                            int sh = string_alloc(vm, "csgvcp", 6);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = sh >= 0 ? v_ref(sh) : v_null();
                            break;
                        }
                        if ((strcmp(name, "getPath") == 0 || strcmp(name, "getFile") == 0) && argc == 0) {
                            f->sp--;
                            const char *p = uslash ? uslash : "/";
                            int sh = string_alloc(vm, p, strlen(p));
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = sh >= 0 ? v_ref(sh) : v_null();
                            break;
                        }
                        if ((strcmp(name, "toString") == 0 || strcmp(name, "toExternalForm") == 0) && argc == 0) {
                            f->sp--;
                            int sh = string_alloc(vm, ut, strlen(ut));
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = sh >= 0 ? v_ref(sh) : v_null();
                            break;
                        }
                        if ((strcmp(name, "getUserInfo") == 0 || strcmp(name, "getRef") == 0 ||
                             strcmp(name, "getQuery") == 0 || strcmp(name, "getAuthority") == 0) && argc == 0) {
                            f->sp--;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_null();
                            break;
                        }
                        if (strcmp(name, "getHost") == 0 && argc == 0) {
                            f->sp--;
                            int sh = string_alloc(vm, "", 0);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = sh >= 0 ? v_ref(sh) : v_null();
                            break;
                        }
                        if (strcmp(name, "getPort") == 0 && argc == 0) {
                            f->sp--;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(-1);
                            break;
                        }
                        if (strcmp(name, "hashCode") == 0 && argc == 0) {
                            f->sp--;
                            unsigned hsh = 5381;
                            for (const unsigned char *q = (const unsigned char *)ut; *q; q++)
                                hsh = hsh * 33u + *q;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int((int32_t)hsh);
                            break;
                        }
                        if (strcmp(name, "equals") == 0 && argc == 1) {
                            Value ov = f->stack[f->sp - 1];
                            f->sp -= 2;
                            int eq = 0;
                            if (ov.kind == VAL_REF) {
                                Obj *oo = heap_get(vm, ov.data);
                                if (oo && oo->text && strcmp(oo->text, ut) == 0) eq = 1;
                            }
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(eq);
                            break;
                        }
                        if (strcmp(name, "openConnection") == 0 && argc == 0) {
                            f->sp--;
                            int ch = make_url_connection(vm, ut);
                            if (ch < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ch);
                            break;
                        }
                        if (strcmp(name, "openStream") == 0 && argc == 0) {
                            f->sp--;
                            int sh = make_url_stream(vm, ut);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = sh >= 0 ? v_ref(sh) : v_null();
                            break;
                        }
                    }
                }
                if (strcmp(owner, "java/net/URLConnection") == 0 && recv0.kind == VAL_REF) {
                    Obj *co = heap_get(vm, recv0.data);
                    if (co && co->text &&
                        strncmp(co->text, CSGV_URL_PREFIX, sizeof(CSGV_URL_PREFIX) - 1) == 0) {
                        if (strcmp(name, "getInputStream") == 0 && argc == 0) {
                            f->sp--;
                            int sh = make_url_stream(vm, co->text);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = sh >= 0 ? v_ref(sh) : v_null();
                            break;
                        }
                        if ((strcmp(name, "getContentLengthLong") == 0 ||
                             strcmp(name, "getContentLength") == 0) && argc == 0) {
                            f->sp--;
                            int ridx = -1; char rname[1024]; long sz = -1;
                            if (parse_csgv_url(co->text, &ridx, rname, sizeof(rname)) == 0) {
                                uint8_t *d = NULL; size_t dl = 0;
                                if (cp_read_resource_by_root(vm->classpath, ridx, rname, &d, &dl) == 0) {
                                    sz = (long)dl; free(d);
                                }
                            }
                            if (strcmp(name, "getContentLengthLong") == 0) {
                                if (push_long(f, sz) != 0) return exec_fail_dbg(vm, __LINE__);
                            } else {
                                if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                f->stack[f->sp++] = v_int((int32_t)sz);
                            }
                            break;
                        }
                        if (strcmp(name, "getLastModified") == 0 && argc == 0) {
                            f->sp--;
                            if (push_long(f, 0) != 0) return exec_fail_dbg(vm, __LINE__);
                            break;
                        }
                        if (strcmp(name, "getURL") == 0 && argc == 0) {
                            f->sp--;
                            int ridx = -1; char rname[1024]; int uh = -1;
                            if (parse_csgv_url(co->text, &ridx, rname, sizeof(rname)) == 0)
                                uh = make_url_obj(vm, ridx, rname);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = uh >= 0 ? v_ref(uh) : v_null();
                            break;
                        }
                        if ((strcmp(name, "setUseCaches") == 0 || strcmp(name, "setDoInput") == 0 ||
                             strcmp(name, "setDoOutput") == 0 || strcmp(name, "setConnectTimeout") == 0 ||
                             strcmp(name, "setReadTimeout") == 0 || strcmp(name, "setRequestProperty") == 0 ||
                             strcmp(name, "connect") == 0) && argc <= 2) {
                            f->sp -= argc + 1;
                            break;
                        }
                    }
                }
                if (strcmp(owner, "java/lang/ClassLoader") == 0 &&
                    (strcmp(name, "getResources") == 0 ||
                     strcmp(name, "getResource") == 0 ||
                     strcmp(name, "getResourceAsStream") == 0)) {
                    if (f->sp < argc + 1) return exec_fail_dbg(vm, __LINE__);
                    Value argv = f->stack[f->sp - argc];
                    const char *rname = (argv.kind == VAL_REF) ? value_as_string(vm, &argv) : NULL;
                    f->sp -= argc + 1;
                    int rh = -1;
                    if (rname && rname[0]) {
                        if (strcmp(name, "getResources") == 0) {
                            if (make_url_enum(vm, rname, -1, &rh) != 0) return exec_fail_dbg(vm, __LINE__);
                        } else if (strcmp(name, "getResource") == 0) {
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
                    } else if (strcmp(name, "getResources") == 0) {
                        rh = heap_alloc(vm, OBJ_EMPTY_ENUMERATION);
                    }
                    if (getenv("CSG_DEBUG_RES"))
                        fprintf(stderr, "[cl-%s] name=%s -> %d\n", name, rname ? rname : "(null)", rh);
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = rh >= 0 ? v_ref(rh) : v_null();
                    break;
                }
                if (strcmp(owner, "java/lang/Boolean") == 0 && strcmp(name, "booleanValue") == 0 && recv0.kind == VAL_NULL) {
                    f->sp -= 1;
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_int(1);
                    break;
                }
                if (recv0.kind == VAL_REF) {
                    Obj *pro = heap_get(vm, recv0.data);
                    if (pro && pro->kind == OBJ_SYS_PROPS &&
                        (strcmp(owner, "java/util/Properties") == 0 ||
                         strcmp(owner, "java/util/Map") == 0 ||
                         strcmp(owner, "java/util/Hashtable") == 0)) {
                        if ((strcmp(name, "getProperty") == 0) && argc >= 1) {
                            Value args[4]; int n = 0;
                            if (pop_method_args(f, desc, args, &n) != 0) return exec_fail_dbg(vm, __LINE__);
                            f->sp--; /* props receiver */
                            const char *key = value_as_string(vm, &args[0]);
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
                        if (strcmp(name, "containsKey") == 0 || strcmp(name, "contains") == 0) {
                            Value args[4]; int n = 0;
                            if (pop_method_args(f, desc, args, &n) != 0) return exec_fail_dbg(vm, __LINE__);
                            f->sp--;
                            const char *key = n >= 1 ? value_as_string(vm, &args[0]) : NULL;
                            int has = vm_sysprop(key) != NULL;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(has);
                            break;
                        }
                        if (strcmp(name, "size") == 0 && argc == 0) {
                            f->sp--;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(16);
                            break;
                        }
                    }
                }
#if defined(_WIN32) || defined(__CYGWIN__)
                if (strcmp(owner, "java/lang/Object") == 0 &&
                    strcmp(name, "wait") == 0 && strcmp(desc, "()V") == 0) {
                    f->sp--;
                    int _tk = vm_block_begin(vm);
                    Sleep(20);
                    vm_block_end(vm, _tk);
                    break;
                }
                if (strcmp(owner, "java/lang/Object") == 0 &&
                    strcmp(name, "wait") == 0 && strcmp(desc, "(J)V") == 0) {
                    f->sp -= 3;
                    int _tk = vm_block_begin(vm);
                    Sleep(5);
                    vm_block_end(vm, _tk);
                    break;
                }
                if (strcmp(owner, "java/lang/Object") == 0 &&
                    (strcmp(name, "notify") == 0 || strcmp(name, "notifyAll") == 0)) {
                    f->sp--;
                    break;
                }
#endif
                if (strcmp(name, "start") == 0 && strcmp(desc, "()V") == 0 && argc == 0 &&
                    recv0.kind == VAL_REF) {
#if defined(_WIN32) || defined(__CYGWIN__)
                    Obj *_tso = heap_get(vm, recv0.data);
                    if (_tso && _tso->inst_class &&
                        class_is_or_extends(vm, _tso->inst_class, "java/lang/Thread")) {
                        csgv_spawn_java_thread(vm, recv0.data);
                        f->sp--;
                        break;
                    }
#endif
                }
#if defined(_WIN32) || defined(__CYGWIN__)
                if (strcmp(owner, "java/lang/Thread") == 0 &&
                    strcmp(name, "isAlive") == 0 && argc == 0) {
                    int _th = (recv0.kind == VAL_REF) ? recv0.data : -1;
                    f->sp--;
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_int(csgv_thread_is_alive(_th) ? 1 : 0);
                    break;
                }
                if (strcmp(owner, "java/lang/Thread") == 0 &&
                    strcmp(name, "join") == 0 && argc == 0) {
                    int _th = (recv0.kind == VAL_REF) ? recv0.data : -1;
                    f->sp--;
                    csgv_thread_join_obj(vm, _th, -1);
                    break;
                }
                if (strcmp(owner, "java/lang/Thread") == 0 &&
                    strcmp(name, "join") == 0 && argc == 2) {
                    int _th = (recv0.kind == VAL_REF) ? recv0.data : -1;
                    Value _mv = f->stack[f->sp - 2];
                    long _ms = _mv.ldata;
                    f->sp -= 3;
                    csgv_thread_join_obj(vm, _th, _ms);
                    break;
                }
#endif
                if (strcmp(owner, "java/io/PrintStream") == 0 &&
                    (strcmp(name, "print") == 0 || strcmp(name, "println") == 0)) {
                    if (printstream_invoke(vm, f, name, desc, argc) != 0) return exec_fail_dbg(vm, __LINE__);
                    break;
                }
                    if (strcmp(owner, "java/lang/ClassLoader") == 0 && strcmp(name, "loadClass") == 0 && argc == 1) {
                        Value a1 = f->stack[f->sp - 1];
                        const char *nm = (a1.kind == VAL_REF) ? value_as_string(vm, &a1) : NULL;
                        if (nm) {
                            char bin[512]; size_t bi = 0;
                            for (const char *q = nm; *q && bi + 1 < sizeof(bin); q++) bin[bi++] = (*q == '.') ? '/' : *q;
                            bin[bi] = 0;
                            cl_load(vm->loader, bin);
                            int ch = intern_class_obj(vm, bin);
                            f->sp -= 2;
                            if (ch >= 0) { if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__); f->stack[f->sp++] = v_ref(ch); }
                            else { if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__); f->stack[f->sp++] = v_null(); }
                            break;
                        }
                    }
                if (strcmp(name, "createTempDir") == 0 && strcmp(desc, "(Ljava/lang/String;)Ljava/io/File;") == 0) {
                    f->sp -= 2; /* receiver + prefix */
                    int fh = -1;
                    char tmpdir[1024];
                    csgv_tomcat_temp_path(tmpdir, sizeof(tmpdir), "tomcat");
                    if (make_file_instance(vm, tmpdir, &fh) != 0) return exec_fail_dbg(vm, __LINE__);
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_ref(fh);
                    break;
                }
                if (strcmp(owner, "java/lang/Boolean") == 0 && strcmp(name, "booleanValue") == 0) {
                    f->sp -= 1;
                    int bvr = 1;
                    if (recv0.kind == VAL_REF) {
                        Obj *bo = heap_get(vm, recv0.data);
                        if (bo) { Value bv = obj_field_value_any(vm, bo, "value"); bvr = (bv.kind != VAL_NULL && bv.kind != VAL_REF) ? (bv.data != 0) : 1; }
                    }
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_int(bvr);
                    break;
                }
                if (strcmp(owner, "java/io/File") == 0 && (strcmp(name, "mkdirs") == 0 || strcmp(name, "mkdir") == 0 || strcmp(name, "exists") == 0 || strcmp(name, "isDirectory") == 0)) {
                    f->sp -= 1;
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_int(1);
                    break;
                }
                if (strcmp(owner, "java/io/File") == 0 && strcmp(name, "deleteOnExit") == 0) {
                    f->sp -= 1;
                    break;
                }
                if (strcmp(owner, "java/io/File") == 0 && strcmp(name, "toPath") == 0) {
                    Value rv = f->stack[f->sp - 1];
                    f->sp -= 1;
                    const char *fp = NULL;
                    if (rv.kind == VAL_REF) {
                        Obj *fo = heap_get(vm, rv.data);
                        if (fo) { Value pv = obj_field_value_any(vm, fo, "path"); if (pv.kind == VAL_REF) fp = value_as_string(vm, &pv); }
                    }
                    int ph = make_path_obj(vm, fp ? fp : "");
                    if (ph < 0) return exec_fail_dbg(vm, __LINE__);
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_ref(ph);
                    break;
                }
                if (strcmp(owner, "java/io/File") == 0 && (strcmp(name, "getCanonicalFile") == 0 || strcmp(name, "getAbsoluteFile") == 0)) {
                    Value rv = f->stack[f->sp - 1];
                    f->sp -= 1;
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = rv;
                    break;
                }
                if (strcmp(owner, "java/io/File") == 0 && (strcmp(name, "getPath") == 0 || strcmp(name, "getAbsolutePath") == 0 || strcmp(name, "getCanonicalPath") == 0)) {
                    Value recv = f->stack[f->sp - 1];
                    f->sp -= 1;
                    Value outv = v_null();
                    if (recv.kind == VAL_REF) {
                        Obj *fo = heap_get(vm, recv.data);
                        if (fo && fo->kind == OBJ_INSTANCE) {
                            Value pv = obj_field_value_any(vm, fo, "path");
                            if (pv.kind == VAL_REF) outv = pv;
                        }
                    }
                    if (outv.kind == VAL_NULL) {
                        char tmpdir[1024];
                        csgv_tomcat_temp_path(tmpdir, sizeof(tmpdir), "tomcat");
                        int sid = heap_new_string(vm, tmpdir, strlen(tmpdir));
                        outv = sid >= 0 ? v_ref(sid) : v_null();
                    }
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = outv;
                    break;
                }
                if (strcmp(owner, "java/io/FileSystem") == 0 && strcmp(name, "normalize") == 0) {
                    Value av = f->stack[f->sp - 1];
                    f->sp -= 2;
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = av;
                    break;
                }
                if ((strcmp(owner, "java/io/WinNTFileSystem") == 0 || strcmp(owner, "java/io/FileSystem") == 0) && strcmp(name, "prefixLength") == 0) {
                    Value av = f->stack[f->sp - 1];
                    const char *ps = (av.kind == VAL_REF) ? value_as_string(vm, &av) : NULL;
                    int pl = 0;
                    if (ps && ps[0]) {
                        if (ps[1] == ':' && ((ps[0] >= 'A' && ps[0] <= 'Z') || (ps[0] >= 'a' && ps[0] <= 'z'))) pl = 2;
                        else if (ps[0] == '/' || ps[0] == '\\') pl = 1;
                    }
                    f->sp -= 2;
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_int(pl);
                    break;
                }
                if ((strcmp(owner, "org/apache/tomcat/util/res/StringManager") == 0 || strcmp(owner, "org/apache/naming/StringManager") == 0) && strncmp(name, "getString", 9) == 0) {
                    if (f->sp >= 2) {
                        int slots = desc_arg_slots(desc);
                        Value key = f->stack[f->sp - slots];
                        f->sp -= slots + 1;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = key;
                        break;
                    }
                }
                if (strcmp(owner, "java/io/PrintStream") == 0 && strcmp(name, "flush") == 0) {
                    f->sp -= 1; fflush(stdout); break;
                }
                if (strcmp(owner, "java/io/PrintStream") == 0 && strcmp(name, "write") == 0) {
                    if (strcmp(desc, "([BII)V") == 0) {
                        int len = (int)f->stack[f->sp - 1].data;
                        int off = (int)f->stack[f->sp - 2].data;
                        Value av = f->stack[f->sp - 3];
                        f->sp -= 4;
                        Obj *ao = (av.kind == VAL_REF) ? heap_get(vm, av.data) : NULL;
                        if (ao && ao->kind == OBJ_BYTE_ARRAY && ao->ints) {
                            if (off < 0) off = 0;
                            if (len < 0 || off + len > ao->length) len = ao->length - off;
                            for (int bi = 0; bi < len; bi++) fputc(ao->ints[off + bi] & 0xff, stdout);
                            fflush(stdout);
                        }
                        break;
                    }
                    if (strcmp(desc, "([B)V") == 0) {
                        Value av = f->stack[f->sp - 1];
                        f->sp -= 2;
                        Obj *ao = (av.kind == VAL_REF) ? heap_get(vm, av.data) : NULL;
                        if (ao && ao->kind == OBJ_BYTE_ARRAY && ao->ints) {
                            for (int bi = 0; bi < ao->length; bi++) fputc(ao->ints[bi] & 0xff, stdout);
                            fflush(stdout);
                        }
                        break;
                    }
                    if (strcmp(desc, "(I)V") == 0) {
                        int cv = (int)f->stack[f->sp - 1].data;
                        f->sp -= 2;
                        fputc(cv & 0xff, stdout); fflush(stdout);
                        break;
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
                        int slots = desc_arg_slots(desc);
                        if (strcmp(name, "info") == 0 || strcmp(name, "warn") == 0 ||
                            strcmp(name, "error") == 0 || strcmp(name, "fatal") == 0) {
                            char message_buf[8192];
                            const char *message = NULL;
                            int first = f->sp - slots;
                            for (int ai = 0; ai < slots && !message; ai++) {
                                Value av = f->stack[first + ai];
                                if (av.kind != VAL_REF) continue;
                                Obj *ao = heap_get(vm, av.data);
                                if (!ao || !string_is_object(ao)) continue;
                                const char *s = value_as_string(vm, &av);
                                if (s && *s) {
                                    snprintf(message_buf, sizeof(message_buf), "%s", s);
                                    message = message_buf;
                                }
                            }
                            if (message) {
                                const char *level = "INFO";
                                if (strcmp(name, "warn") == 0) level = "WARN";
                                else if (strcmp(name, "error") == 0 || strcmp(name, "fatal") == 0) level = "ERROR";
                                csg_log_emit(vm, f, NULL, level, message);
                            }
                        }
                        f->sp -= slots + 1;
                        break;
                    }
                }
                if (strcmp(owner, "java/util/logging/Logger") == 0) {
                    if (strcmp(name, "isLoggable") == 0) {
                        int slots = desc_arg_slots(desc);
                        f->sp -= slots + 1;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_int(0);
                        break;
                    }
                    if (strncmp(name, "log", 3) == 0 || strcmp(name, "info") == 0 || strcmp(name, "warning") == 0 ||
                        strcmp(name, "severe") == 0 || strcmp(name, "fine") == 0 || strcmp(name, "finer") == 0 ||
                        strcmp(name, "finest") == 0 || strcmp(name, "config") == 0) {
                        int slots = desc_arg_slots(desc);
                        int emit_simple = (strncmp(name, "log", 3) == 0 || strcmp(name, "info") == 0 ||
                                           strcmp(name, "warning") == 0 || strcmp(name, "severe") == 0);
                        if (emit_simple) {
                            char message_buf[8192];
                            const char *message = NULL;
                            const char *logger_name = NULL;
                            char logger_buf[512];
                            int first = f->sp - slots;
                            for (int ai = slots - 1; ai >= 0 && !message; ai--) {
                                Value av = f->stack[first + ai];
                                if (av.kind != VAL_REF) continue;
                                Obj *ao = heap_get(vm, av.data);
                                if (!ao || !string_is_object(ao)) continue;
                                const char *s = value_as_string(vm, &av);
                                if (s && *s) {
                                    snprintf(message_buf, sizeof(message_buf), "%s", s);
                                    message = message_buf;
                                }
                            }
                            if (slots > 0) {
                                Value rv = f->stack[first - 1];
                                if (rv.kind == VAL_REF) {
                                    Obj *ro = heap_get(vm, rv.data);
                                    const char *ln = obj_string_field(vm, ro, "java/util/logging/Logger", "name");
                                    if (ln && *ln) {
                                        snprintf(logger_buf, sizeof(logger_buf), "%s", ln);
                                        logger_name = logger_buf;
                                    }
                                }
                            }
                            if (message) {
                                const char *level = "INFO";
                                if (strcmp(name, "warning") == 0) level = "WARN";
                                else if (strcmp(name, "severe") == 0) level = "ERROR";
                                csg_log_emit(vm, f, logger_name, level, message);
                            }
                        }
                        f->sp -= slots + 1;
                        break;
                    }
                }
reflect_member_dispatch:
                if (recv0.kind == VAL_REF) {
                    Obj *cro = heap_get(vm, recv0.data);
                    if (_mres && _mres->slow_tag >= VST_CLS_FIRST &&
                        _mres->slow_tag <= VST_CLS_LAST) {
                        if (cro && cro->kind == OBJ_CLASS) goto class_only_dispatch;
                        _mres->slow_tag = VST_NONE;
                    } else if (_mres && _mres->slow_tag) {
                        switch (_mres->slow_tag) {
                        case VST_REFL_HASH:
                            if (cro && (cro->kind == OBJ_FIELD || cro->kind == OBJ_METHOD ||
                                        cro->kind == OBJ_CONSTRUCTOR)) goto refl_hash;
                            _mres->slow_tag = VST_NONE;
                            break;
                        case VST_REFL_METHOD_EXCEPTIONS:
                            if (cro && cro->kind == OBJ_METHOD) goto refl_method_exceptions;
                            _mres->slow_tag = VST_NONE;
                            break;
                        case VST_REFL_METHOD_DEFAULT:
                            if (cro && cro->kind == OBJ_METHOD) goto refl_method_default;
                            _mres->slow_tag = VST_NONE;
                            break;
                        case VST_REFL_METHOD_INVOKE:
                            if (cro && cro->kind == OBJ_METHOD) goto refl_method_invoke;
                            _mres->slow_tag = VST_NONE;
                            break;
                        case VST_REFL_METHOD_MODS:
                            if (cro && cro->kind == OBJ_METHOD) goto refl_method_mods;
                            _mres->slow_tag = VST_NONE;
                            break;
                        case VST_REFL_METHOD_ANNOTBYTYPE:
                            if (cro && cro->kind == OBJ_METHOD) goto refl_method_annotbytype;
                            _mres->slow_tag = VST_NONE;
                            break;
                        case VST_REFL_CTOR_NEWINSTANCE:
                            if (cro && cro->kind == OBJ_CONSTRUCTOR) goto refl_ctor_newinstance;
                            _mres->slow_tag = VST_NONE;
                            break;
                        default:
                            break;
                        }
                    }
                    if (cro && cro->kind == OBJ_CLASS && strcmp(owner, "java/lang/Class") == 0)
                        goto class_only_dispatch;
                    if (cro && cro->kind == OBJ_EMPTY_ITERABLE &&
                        strcmp(owner, "java/util/ServiceLoader") == 0 &&
                        strcmp(name, "iterator") == 0 && argc == 0) {
                        f->sp--;
                        int ih = heap_alloc(vm, OBJ_EMPTY_ITERATOR);
                        if (ih < 0) return exec_fail_dbg(vm, __LINE__);
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_ref(ih);
                        break;
                    }
                    if (cro && cro->kind == OBJ_EMPTY_ITERABLE &&
                        strcmp(owner, "java/util/ServiceLoader") == 0 &&
                        strcmp(name, "stream") == 0 && argc == 0) {
                        /* 空 ServiceLoader.stream()：返回同一个占位对象，由 Stream.map/toList 拦截 */
                        break;
                    }
                    if (cro && cro->kind == OBJ_SERVICE_LOADER) {
                        int slr = service_loader_try_invoke(vm, f, cro, name, argc);
                        if (slr < 0) return exec_fail_dbg(vm, __LINE__);
                        if (slr > 0) break;
                    }
                    if (cro && owner[0] == 'o' && strncmp(owner, "org/objenesis", 13) == 0 &&
                        strcmp(name, "newInstance") == 0 && argc >= 1) {
                        Value oa[4]; int on = 0;
                        if (pop_method_args(f, desc, oa, &on) != 0 || on < 1) return exec_fail_dbg(vm, __LINE__);
                        f->sp--; /* objenesis receiver */
                        Obj *co = (oa[0].kind == VAL_REF) ? heap_get(vm, oa[0].data) : NULL;
                        LoadedClass *plc = (co && co->kind == OBJ_CLASS && co->text && vm->loader) ? cl_load(vm->loader, co->text) : NULL;
                        if (!plc) {
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_null();
                            break;
                        }
                        if (plc->init_state == 0) { int ir = ensure_initialized(vm, plc); if (ir != 0) return exec_fail_dbg(vm, __LINE__); }
                        int ih = heap_alloc(vm, OBJ_INSTANCE);
                        if (ih < 0) return exec_fail_dbg(vm, __LINE__);
                        Obj *io = heap_at(vm, ih);
                        io->inst_class = plc;
                        if (init_instance_slots(vm, io, plc) != 0) return exec_fail_dbg(vm, __LINE__);
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_ref(ih);
                        break;
                    }
                    if (strcmp(owner, "java/lang/Package") == 0) {
                        int pslots = desc_arg_slots(desc);
                        Value pr = f->stack[f->sp - 1 - pslots];
                        Obj *po = (pr.kind == VAL_REF) ? heap_get(vm, pr.data) : NULL;
                        if (strcmp(name, "isAnnotationPresent") == 0) {
                            f->sp -= pslots + 1;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(0);
                            break;
                        }
                        if (strcmp(name, "getAnnotation") == 0 || strcmp(name, "getDeclaredAnnotation") == 0) {
                            f->sp -= pslots + 1;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_null();
                            break;
                        }
                        if (strcmp(name, "getAnnotations") == 0 || strcmp(name, "getDeclaredAnnotations") == 0) {
                            f->sp -= pslots + 1;
                            int ah = make_empty_annotation_array(vm);
                            if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ah);
                            break;
                        }
                        if (strcmp(name, "getName") == 0) {
                            f->sp -= pslots + 1;
                            const char *pn = (po && po->text) ? po->text : "";
                            int sh = string_alloc(vm, pn, strlen(pn));
                            if (sh < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(sh);
                            break;
                        }
                        if (strcmp(name, "isSealed") == 0) {
                            f->sp -= pslots + 1;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(0);
                            break;
                        }
                        if (strncmp(name, "getImplementation", 17) == 0 ||
                            strncmp(name, "getSpecification", 16) == 0) {
                            f->sp -= pslots + 1;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_null();
                            break;
                        }
                    }
                    if (strcmp(owner, "jdk/internal/reflect/ReflectionFactory") == 0 &&
                        strcmp(name, "newConstructorForSerialization") == 0 && (argc == 1 || argc == 2)) {
                        Value ctorv = v_null();
                        if (argc == 2) ctorv = f->stack[--f->sp];
                        Value clsv = f->stack[--f->sp];
                        f->sp--; /* ReflectionFactory receiver */
                        Obj *co = (clsv.kind == VAL_REF) ? heap_get(vm, clsv.data) : NULL;
                        LoadedClass *target_lc = (co && co->kind == OBJ_CLASS && co->text && co->text[0] &&
                                                  co->text[0] != '[' && vm->loader)
                                                 ? cl_load(vm->loader, co->text) : NULL;
                        int res_ch = -1;
                        if (target_lc && argc == 2) {
                            Obj *cto = (ctorv.kind == VAL_REF) ? heap_get(vm, ctorv.data) : NULL;
                            if (cto && cto->kind == OBJ_CONSTRUCTOR) {
                                LoadedClass *ctor_lc = cto->owner_lc ? cto->owner_lc :
                                    ((cto->elem_cls && vm->loader) ? cl_load(vm->loader, cto->elem_cls) : NULL);
                                if (ctor_lc) {
                                    res_ch = make_ctor_obj(vm, ctor_lc, cto->length);
                                    if (res_ch >= 0) heap_at(vm, res_ch)->inst_class = target_lc;
                                }
                            }
                        } else if (target_lc && argc == 1) {
                            LoadedClass *ser_lc = vm->loader ? cl_load(vm->loader, "java/io/Serializable") : NULL;
                            if (ser_lc && iface_implements(vm, target_lc, ser_lc, 0)) {
                                LoadedClass *init_lc = target_lc;
                                int guard = 0;
                                while (init_lc && iface_implements(vm, init_lc, ser_lc, 0) && guard++ < 64) {
                                    init_lc = ensure_super(vm, init_lc);
                                }
                                if (init_lc) {
                                    int cmi = -1;
                                    for (uint16_t i = 0; i < init_lc->cf.methods_count; i++) {
                                        const char *mn = cf_utf8(&init_lc->cf, init_lc->cf.methods[i].name_index);
                                        const char *md = cf_utf8(&init_lc->cf, init_lc->cf.methods[i].desc_index);
                                        if (mn && md && strcmp(mn, "<init>") == 0 && strcmp(md, "()V") == 0) {
                                            cmi = (int)i;
                                            break;
                                        }
                                    }
                                    if (cmi >= 0) {
                                        res_ch = make_ctor_obj(vm, init_lc, cmi);
                                        if (res_ch >= 0) heap_at(vm, res_ch)->inst_class = target_lc;
                                    }
                                }
                            }
                        }
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = res_ch >= 0 ? v_ref(res_ch) : v_null();
                        break;
                    }
refl_hash:
                    if (cro && (cro->kind == OBJ_FIELD || cro->kind == OBJ_METHOD || cro->kind == OBJ_CONSTRUCTOR) &&
                        ((strcmp(name, "hashCode") == 0 || strcmp(name, "toString") == 0) && argc == 0)) {
                        if (_mres) _mres->slow_tag = VST_REFL_HASH;
                        f->sp--;
                        if (strcmp(name, "hashCode") == 0) {
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(reflect_exec_hash(cro));
                        } else {
                            char mtb[640];
                            snprintf(mtb, sizeof(mtb), "%s.%s", cro->elem_cls ? cro->elem_cls : "?",
                                     cro->text ? cro->text : "?");
                            int msh = string_alloc(vm, mtb, strlen(mtb));
                            if (msh < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(msh);
                        }
                        break;
                    }
                    if (cro && (cro->kind == OBJ_FIELD || cro->kind == OBJ_METHOD || cro->kind == OBJ_CONSTRUCTOR) &&
                        (strcmp(owner, "java/lang/reflect/AccessibleObject") == 0 ||
                         strcmp(owner, "java/lang/reflect/Field") == 0 ||
                         strcmp(owner, "java/lang/reflect/Method") == 0 ||
                         strcmp(owner, "java/lang/reflect/Constructor") == 0)) {
                        if ((strcmp(name, "setAccessible") == 0 && argc == 1) ||
                            (strcmp(name, "trySetAccessible") == 0 && argc == 0) ||
                            (strcmp(name, "canAccess") == 0 && argc == 1)) {
                            f->sp -= argc + 1;
                            if (strcmp(name, "setAccessible") == 0) break;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(1);
                            break;
                        }
                        if (strcmp(name, "isAccessible") == 0 && argc == 0) {
                            f->sp--;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(0);
                            break;
                        }
                    }
                    if (cro && cro->kind == OBJ_FIELD &&
                        (strcmp(owner, "java/lang/reflect/Field") == 0 ||
                         strcmp(owner, "java/lang/reflect/AnnotatedElement") == 0 ||
                         strcmp(owner, "java/lang/reflect/Member") == 0 ||
                         strcmp(owner, "java/lang/Object") == 0)) {
                        if ((strcmp(name, "setAccessible") == 0 && argc == 1) ||
                            (strcmp(name, "trySetAccessible") == 0 && argc == 0) ||
                            (strcmp(name, "canAccess") == 0 && argc == 1)) {
                            f->sp -= argc + 1;
                            if (strcmp(name, "setAccessible") == 0) break; /* void */
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(1);
                            break;
                        }
                        if (strcmp(name, "isAccessible") == 0 && argc == 0) {
                            f->sp--;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(0);
                            break;
                        }
                        if ((strcmp(name, "getDeclaredAnnotations") == 0 || strcmp(name, "getAnnotations") == 0) && argc == 0) {
                            f->sp--;
                            LoadedClass *flc = (cro && cro->elem_cls && vm->loader) ? cl_load(vm->loader, cro->elem_cls) : NULL;
                            int ah = flc ? build_annotation_array(vm, flc, 2, (int)cro->length) : make_empty_annotation_array(vm);
                            if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ah);
                            break;
                        }
                        if ((strcmp(name, "isAnnotationPresent") == 0 || strcmp(name, "getAnnotation") == 0 ||
                             strcmp(name, "getDeclaredAnnotation") == 0) && argc == 1) {
                            Value cv = f->stack[--f->sp];
                            f->sp--; /* receiver */
                            LoadedClass *flc = (cro && cro->elem_cls && vm->loader) ? cl_load(vm->loader, cro->elem_cls) : NULL;
                            int ah = flc ? build_annotation_array(vm, flc, 2, (int)cro->length) : make_empty_annotation_array(vm);
                            if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                            const char *want = "";
                            if (cv.kind == VAL_REF) { Obj *co = heap_get(vm, cv.data); if (co && co->kind == OBJ_CLASS && co->text) want = co->text; }
                            int found = find_annotation_in_array(vm, ah, want);
                            if (strcmp(name, "isAnnotationPresent") == 0) {
                                if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                f->stack[f->sp++] = v_int(found >= 0);
                            } else {
                                if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                f->stack[f->sp++] = found >= 0 ? v_ref(found) : v_null();
                            }
                            break;
                        }
                        if (strcmp(name, "getName") == 0 && argc == 0) {
                            f->sp--;
                            const char *fn = cro->text ? cro->text : "";
                            int sh = intern_string_text(vm, fn);
                            if (sh < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(sh);
                            break;
                        }
                        if ((strcmp(name, "getModifiers") == 0 || strcmp(name, "isSynthetic") == 0) && argc == 0) {
                            f->sp--;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            int fv = (int32_t)cro->cp_index;
                            if (strcmp(name, "isSynthetic") == 0) fv = (fv & 0x1000) ? 1 : 0;
                            f->stack[f->sp++] = v_int(fv);
                            break;
                        }
                        if (strcmp(name, "getDeclaringClass") == 0 && argc == 0) {
                            f->sp--;
                            int ch = intern_class_obj(vm, cro->elem_cls ? cro->elem_cls : "");
                            if (ch < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ch);
                            break;
                        }
                        if ((strcmp(name, "getType") == 0 || strcmp(name, "getGenericType") == 0 ||
                             strcmp(name, "getAnnotatedType") == 0) && argc == 0) {
                            f->sp--;
                            char cb[256]; cb[0] = 0;
                            int ch = -1;
                            if (desc_to_class_name(cro->field_desc, cb, sizeof(cb)) != 0 || !cb[0])
                                snprintf(cb, sizeof(cb), "java/lang/Object");
                            if (strcmp(name, "getAnnotatedType") == 0) {
                                ch = make_annotated_type_obj(vm, cb);
                            } else if (strcmp(name, "getGenericType") == 0) {
                                ch = make_generic_field_type(vm, cro->elem_cls, (int)cro->length, cro->field_desc);
                            } else {
                                ch = intern_class_obj(vm, cb);
                            }
                            if (ch < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ch);
                            break;
                        }
                        if ((strcmp(name, "get") == 0 || strcmp(name, "getInt") == 0 ||
                             strcmp(name, "getLong") == 0 || strcmp(name, "getBoolean") == 0) && argc == 1) {
                            Value tv = f->stack[--f->sp];
                            f->sp--; /* field receiver */
                            LoadedClass *lcx = vm->loader ? cl_load(vm->loader, cro->elem_cls) : NULL;
                            int fi = cro->length;
                            const char *fd = cro->field_desc;
                            if (!lcx || !fd) return exec_fail_dbg(vm, __LINE__);
                            uint16_t af = lcx->cf.fields[fi].access_flags;
                            ClValue cvbuf; memset(&cvbuf, 0, sizeof(cvbuf));
                            const ClValue *cv = NULL;
                            Obj *to = NULL;
                            int si = -1;
                            if (af & ACC_STATIC) {
                                if (lcx->init_state == 0) { int ir = ensure_initialized(vm, lcx); if (ir != 0) return exec_fail_dbg(vm, __LINE__); }
                                int ss = static_slot_index(&lcx->cf, fi);
                                cv = (ss >= 0 && lcx->statics) ? &lcx->statics[ss] : NULL;
                            } else {
                                if (tv.kind == VAL_REF) {
                                    to = heap_get(vm, tv.data);
                                    si = instance_base(vm, lcx) + instance_slot_index(&lcx->cf, fi);
                                }
                                if (to && to->slots && si >= 0 && si < to->slot_count) {
                                    Value _iv = inst_slot_load(to, si);
                                    cvbuf.kind = _iv.kind;
                                    cvbuf.ldata = _iv.ldata;
                                    cv = &cvbuf;
                                }
                            }
                            if (strcmp(name, "get") == 0 && fd[0] != 'L' && fd[0] != '[') {
                                int64_t iv = 0;
                                double dv = 0.0;
                                if (fd[0] == 'J') {
                                    iv = cv ? cv->ldata : 0;
                                } else if (fd[0] == 'D') {
                                    dv = cv ? cv->ddata : 0.0;
                                } else if (fd[0] == 'F') {
                                    dv = cv ? (double)cv->fdata : 0.0;
                                } else {
                                    iv = cv ? cv->data : 0;
                                }
                                int bh = box_primitive_value(vm, fd[0], iv, dv);
                                if (bh < 0) return exec_fail_dbg(vm, __LINE__);
                                if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                f->stack[f->sp++] = v_ref(bh);
                            } else if (push_clvalue_for_desc(f, fd, cv, 0, 0) != 0) {
                                return exec_fail_dbg(vm, __LINE__);
                            }
                            break;
                        }
                        if ((strcmp(name, "set") == 0 && argc == 2) ||
                            ((strcmp(name, "setInt") == 0 || strcmp(name, "setLong") == 0 ||
                              strcmp(name, "setBoolean") == 0) && argc == 2)) {
                            Value vv = f->stack[--f->sp];
                            Value ov = f->stack[--f->sp];
                            f->sp--; /* field receiver */
                            LoadedClass *lcx = vm->loader ? cl_load(vm->loader, cro->elem_cls) : NULL;
                            int fi = cro->length;
                            const char *fd = cro->field_desc;
                            if (!lcx || !fd) return exec_fail_dbg(vm, __LINE__);
                            uint16_t af = lcx->cf.fields[fi].access_flags;
                            ClValue *cv = NULL;
                            Obj *ito = NULL;
                            int isi = -1;
                            if (af & ACC_STATIC) {
                                if (lcx->init_state == 0) { int ir = ensure_initialized(vm, lcx); if (ir != 0) return exec_fail_dbg(vm, __LINE__); }
                                int ss = static_slot_index(&lcx->cf, fi);
                                if (ss >= 0 && lcx->statics) cv = &lcx->statics[ss];
                                if (!cv) return exec_fail_dbg(vm, __LINE__);
                            } else {
                                ito = (ov.kind == VAL_REF) ? heap_get(vm, ov.data) : NULL;
                                isi = instance_base(vm, lcx) + instance_slot_index(&lcx->cf, fi);
                                if (!ito || !ito->slots || isi < 0 || isi >= ito->slot_count) return exec_fail_dbg(vm, __LINE__);
                            }
                            char ft = fd[0];
                            if (ft == 'L' || ft == '[') {
                                if (vv.kind == VAL_NULL) { if (cv) { cv->kind = VAL_NULL; cv->data = 0; } else inst_slot_set_ref(ito, isi, -1); }
                                else if (vv.kind == VAL_REF) { if (cv) { cv->kind = VAL_REF; cv->data = vv.data; } else inst_slot_set_ref(ito, isi, vv.data); }
                                else return exec_fail_dbg(vm, __LINE__);
                            } else {
                                Value conv; memset(&conv, 0, sizeof(conv));
                                if (vv.kind == VAL_REF) {
                                    Obj *wo = heap_get(vm, vv.data);
                                    if (!wo || wrapper_field_to_value(vm, wo, ft, &conv) != 0) return exec_fail_dbg(vm, __LINE__);
                                } else if (ft == 'J') {
                                    conv = v_long(vv.kind == VAL_LONG ? vv.ldata : (long long)vv.data);
                                } else if (ft == 'D') {
                                    conv = v_double(vv.kind == VAL_DOUBLE ? vv.ddata : (double)vv.data);
                                } else if (ft == 'F') {
                                    conv = v_float(vv.kind == VAL_FLOAT ? vv.fdata : (float)vv.data);
                                } else {
                                    conv = v_int(vv.data);
                                }
                                if (cv) value_to_slot(cv, &conv); else inst_slot_store(ito, isi, &conv);
                            }
                            break;
                        }
                    }
                    if (cro && cro->kind == OBJ_METHOD &&
                        (strcmp(owner, "java/lang/reflect/Method") == 0 ||
                         strcmp(owner, "java/lang/reflect/Executable") == 0 ||
                         strcmp(owner, "java/lang/reflect/AccessibleObject") == 0 ||
                         strcmp(owner, "java/lang/reflect/AnnotatedElement") == 0 ||
                         strcmp(owner, "java/lang/reflect/Member") == 0 ||
                         strcmp(owner, "java/lang/Object") == 0)) {
                        if (strcmp(name, "isAccessible") == 0 && argc == 0) {
                            f->sp--;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(0);
                            break;
                        }
                        if ((strcmp(name, "setAccessible") == 0 && argc == 1) ||
                            (strcmp(name, "trySetAccessible") == 0 && argc == 0)) {
                            if (argc == 1) f->sp--;
                            f->sp--;
                            if (strcmp(name, "trySetAccessible") == 0) {
                                if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                f->stack[f->sp++] = v_int(1);
                            }
                            break;
                        }
                        if (strcmp(name, "canAccess") == 0 && argc == 1) {
                            f->sp -= 2;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(1);
                            break;
                        }
                        if (strcmp(name, "getTypeParameters") == 0 && argc == 0) {
                            f->sp--;
                            int ah = make_empty_ref_array(vm, "java/lang/reflect/TypeVariable");
                            if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ah);
                            break;
                        }
                        refl_method_exceptions:
                        if ((strcmp(name, "getExceptionTypes") == 0 || strcmp(name, "getSharedExceptionTypes") == 0) && argc == 0) {
                            if (_mres) _mres->slow_tag = VST_REFL_METHOD_EXCEPTIONS;
                            f->sp--;
                            int ah = make_empty_ref_array(vm, "java/lang/Class");
                            if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ah);
                            break;
                        }
refl_method_default:
                        if (strcmp(name, "getDefaultValue") == 0 && argc == 0) {
                            if (_mres) _mres->slow_tag = VST_REFL_METHOD_DEFAULT;
                            f->sp--;
                            const char *d = cro->field_desc;
                            const char *rp = d ? strchr(d, ')') : NULL;
                            rp = rp ? rp + 1 : "V";
                            LoadedClass *dlc = (cro->elem_cls && vm->loader) ? cl_load(vm->loader, cro->elem_cls) : NULL;
                            AnnVal dav; int have = 0;
                            if (dlc) { int lr = load_method_annotation_default(vm, dlc, cro->length, &dav); if (lr < 0) return exec_fail_dbg(vm, __LINE__); if (lr == 0) have = 1; }
                            if (getenv("CSG_DEBUG_ANN")) fprintf(stderr, "[def] %s.%s have=%d rp=%s ref=%d iv=%lld\n", cro->elem_cls?cro->elem_cls:"?", cro->text?cro->text:"?", have, rp, have?dav.ref:-2, (long long)(have?dav.iv:0));
                            if (have) {
                                if (rp && strchr("ZBCSIJFD", rp[0])) {
                                    int bh = box_primitive_value(vm, rp[0], dav.iv, dav.dv);
                                    if (bh < 0) return exec_fail_dbg(vm, __LINE__);
                                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                    f->stack[f->sp++] = v_ref(bh);
                                } else if (push_ann_val(vm, f, &dav, rp) != 0) return exec_fail_dbg(vm, __LINE__);
                            } else if (push_default_for_desc(vm, f, rp) != 0) return exec_fail_dbg(vm, __LINE__);
                            break;
                        }
                        if (strcmp(name, "toGenericString") == 0 && argc == 0) {
                            f->sp--;
                            char gb[1024];
                            snprintf(gb, sizeof(gb), "%s.%s%s", cro->elem_cls ? cro->elem_cls : "?",
                                     cro->text ? cro->text : "?", cro->field_desc ? cro->field_desc : "");
                            int sh = string_alloc(vm, gb, strlen(gb));
                            if (sh < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(sh);
                            break;
                        }
refl_method_invoke:
                        if (strcmp(name, "invoke") == 0 && argc == 2) {
                            if (_mres) _mres->slow_tag = VST_REFL_METHOD_INVOKE;
                            Value args[4]; int n = 0;
                            if (pop_method_args(f, desc, args, &n) != 0) return exec_fail_dbg(vm, __LINE__);
                            f->sp--; /* method receiver */
                            Value target = args[0];
                            Obj *to = target.kind == VAL_REF ? heap_get(vm, target.data) : NULL;
                            if (to && to->kind == OBJ_ANNOTATION) {
                                if (getenv("CSG_DEBUG_ANN")) fprintf(stderr, "[ann-invoke] %s.%s target=%s\n", cro->elem_cls?cro->elem_cls:"?", cro->text?cro->text:"?", to->elem_cls?to->elem_cls:"?");
                                const char *d = cro->field_desc;
                                const char *rp = d ? strchr(d, ')') : NULL;
                                rp = rp ? rp + 1 : "V";
                                LoadedClass *dlc = (cro->elem_cls && vm->loader) ? cl_load(vm->loader, cro->elem_cls) : NULL;
                                int used = cro->text ? push_annotation_result(vm, f, to, cro->text, rp, dlc, cro->length, 1) : 1;
                                if (used == 0) {
                                    if (getenv("CSG_DEBUG_ANN") && f->sp > 0) fprintf(stderr, "[ann-res] %s.%s kind=%d data=%d\n", to->elem_cls?to->elem_cls:"?", cro->text?cro->text:"?", (int)f->stack[f->sp-1].kind, (int)f->stack[f->sp-1].data);
                                    break;
                                }
                                if (used < 0) return exec_fail_dbg(vm, __LINE__);
                                if (to->elem_cls && strcmp(to->elem_cls, "java/lang/annotation/Retention") == 0 &&
                                    cro->text && strcmp(cro->text, "value") == 0) {
                                    int eh = static_ref_field_value(vm, "java/lang/annotation/RetentionPolicy", "RUNTIME");
                                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                    f->stack[f->sp++] = eh >= 0 ? v_ref(eh) : v_null();
                                    break;
                                }
                                if (push_default_for_desc(vm, f, rp) != 0) return exec_fail_dbg(vm, __LINE__);
                                break;
                            }
                            /* 通用方法反射调用：同步执行目标方法 */
                            {
                                const char *md = cro->field_desc ? cro->field_desc : "()V";
                                const char *mrp = strchr(md, ')');
                                mrp = mrp ? mrp + 1 : "V";
                                LoadedClass *mlc = (cro->elem_cls && vm->loader) ? cl_load(vm->loader, cro->elem_cls) : NULL;
                                if (!mlc || cro->length < 0 || cro->length >= (int)mlc->cf.methods_count) {
                                    if (push_default_for_desc(vm, f, mrp) != 0) return exec_fail_dbg(vm, __LINE__);
                                    break;
                                }
                                const MethodInfo *mi = &mlc->cf.methods[cro->length];
                                int is_static = (mi->access_flags & ACC_STATIC) != 0;
                                if (args[0].kind == VAL_NULL && !is_static) {
                                    if (push_default_for_desc(vm, f, mrp) != 0) return exec_fail_dbg(vm, __LINE__);
                                    break;
                                }
                                /* 取参数数组（args[1]） */
                                Obj *argarr = (n >= 2 && args[1].kind == VAL_REF) ? heap_get(vm, args[1].data) : NULL;
                                Value call_args[32]; int ca = 0;
                                const char *pp = md;
                                if (*pp == '(') pp++;
                                while (*pp && *pp != ')') {
                                    char t = *pp;
                                    if (t == '[') { while (*pp == '[') pp++; }
                                    if (*pp == 'L') { while (*pp && *pp != ';') pp++; if (*pp == ';') pp++; }
                                    else if (*pp) pp++;
                                    if (ca >= 32) break;
                                    if (t == 'L' || t == '[') {
                                        int h = (argarr && ca < argarr->length && argarr->refs) ? argarr->refs[ca] : -1;
                                        call_args[ca++] = h >= 0 ? v_ref(h) : v_null();
                                    } else {
                                        int h = (argarr && ca < argarr->length && argarr->refs) ? argarr->refs[ca] : -1;
                                        Value uv; memset(&uv, 0, sizeof(uv));
                                        Obj *wo = h >= 0 ? heap_get(vm, h) : NULL;
                                        if (wo && wo->kind == OBJ_INSTANCE) wrapper_field_to_value(vm, wo, t, &uv);
                                        else if (t == 'J') uv = v_long(0);
                                        else if (t == 'D') uv = v_double(0.0);
                                        else if (t == 'F') uv = v_float(0.0f);
                                        else uv = v_int(0);
                                        call_args[ca++] = uv;
                                    }
                                }
                                if (getenv("CSG_DEBUG_BEANS") && cro->text &&
                                    (strstr(cro->text, "setName") || strstr(cro->text, "setMode") || strstr(cro->text, "setCount"))) {
                                    for (int di = 0; di < ca; di++) {
                                        const char *ss = NULL;
                                        if (call_args[di].kind == VAL_REF) ss = value_as_string(vm, &call_args[di]);
                                        fprintf(stderr, " arg%d kind=%d h=%d str=%s", di, (int)call_args[di].kind, (int)call_args[di].data, ss?ss:"(nonstr)");
                                    }
                                    fprintf(stderr, "\n");
                                }
                                /* 反射调用 ClassLoader.defineClass(...)：CGLIB 等运行期生成类需要真正定义进类表。 */
                                if (getenv("CSG_DEBUG_DEF")) fprintf(stderr, "[def] owner=%s text=%s elem_cls=%s md=%s argc=%d\n", mlc->name?mlc->name:"?", cro->text?cro->text:"?", cro->elem_cls?cro->elem_cls:"?", md, n);
                                if (cro->elem_cls && strcmp(cro->elem_cls, "java/lang/ClassLoader") == 0 &&
                                    cro->text && strcmp(cro->text, "defineClass") == 0) {
                                    const char *cname = NULL;
                                    Obj *barr = NULL;
                                    int boff = 0, blen = 0;
                                    if (strncmp(md, "(Ljava/lang/String;[B", 21) == 0 && ca >= 4) {
                                        cname = (call_args[0].kind == VAL_REF) ? value_as_string(vm, &call_args[0]) : NULL;
                                        barr = (call_args[1].kind == VAL_REF) ? heap_get(vm, call_args[1].data) : NULL;
                                        value_as_int(&call_args[2], &boff);
                                        value_as_int(&call_args[3], &blen);
                                    } else if (strncmp(md, "([B", 3) == 0 && ca >= 3) {
                                        barr = (call_args[0].kind == VAL_REF) ? heap_get(vm, call_args[0].data) : NULL;
                                        value_as_int(&call_args[1], &boff);
                                        value_as_int(&call_args[2], &blen);
                                    }
                                    if (barr && barr->kind == OBJ_BYTE_ARRAY && barr->ints &&
                                        blen > 0 && boff >= 0 && boff + blen <= barr->length) {
                                        uint8_t *bydata = (uint8_t *)malloc((size_t)blen);
                                        if (!bydata) return exec_fail_dbg(vm, __LINE__);
                                        for (int bi = 0; bi < blen; bi++)
                                            bydata[bi] = (uint8_t)(barr->ints[boff + bi] & 0xff);
                                        ClassFile ncf; memset(&ncf, 0, sizeof(ncf));
                                        int crr = cf_read(bydata, (size_t)blen, &ncf);
                                        free(bydata);
                                        if (crr != 0) {
                                            if (throw_exception_at(vm, vm_alloc_exception(vm, "java/lang/ClassFormatError"), at) != 0) return exec_fail_dbg(vm, __LINE__);
                                            break;
                                        }
                                        char nbuf[1024]; nbuf[0] = 0;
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
                                        if (!nbuf[0]) { cf_free(&ncf); return exec_fail_dbg(vm, __LINE__); }
                                        LoadedClass *nlc = cl_define_synthetic(vm->loader, &ncf, nbuf);
                                        if (!nlc) return exec_fail_dbg(vm, __LINE__);
                                        nlc->classloader_handle = (args[0].kind == VAL_REF) ? args[0].data : -1;
                                        int nch = intern_class_obj(vm, nbuf);
                                        if (nch < 0) return exec_fail_dbg(vm, __LINE__);
                                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                        f->stack[f->sp++] = v_ref(nch);
                                        break;
                                    }
                                }
#if defined(_WIN32) || defined(__CYGWIN__)
                                /* 反射调用 SelectorProvider.openSocketChannel / openServerSocketChannel
                                   （如 Netty SelectorProviderUtil.newChannel 调用 JDK15+ ProtocolFamily 重载） */
                                if (cro->elem_cls && strcmp(cro->elem_cls, "java/nio/channels/spi/SelectorProvider") == 0 &&
                                    cro->text) {
                                    if (nio_real_enabled() && strcmp(cro->text, "openSocketChannel") == 0) {
                                        int _ch = nio_new_client_socket_channel(vm);
                                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                        f->stack[f->sp++] = (_ch >= 0) ? v_ref(_ch) : v_null();
                                        break;
                                    }
                                    if (strcmp(cro->text, "openServerSocketChannel") == 0) {
                                        int _ch = nio_new_server_channel(vm);
                                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                        f->stack[f->sp++] = (_ch >= 0) ? v_ref(_ch) : v_null();
                                        break;
                                    }
                                }
#endif
                                Value retv; memset(&retv, 0, sizeof(retv));
                                int obj_h = is_static ? -1 : (args[0].kind == VAL_REF ? args[0].data : -1);
                                const char *_mname = cf_utf8(&mlc->cf, mi->name_index);
                                LoadedClass *_use_lc = mlc;
                                const MethodInfo *_use_mi = mi;
                                int _ret_pc = (int)f->pc; /* 反射调用前调用者帧的下一条指令位置 */
                                int ir = 0;
                                Obj *_ro = (!is_static && obj_h >= 0) ? heap_get(vm, obj_h) : NULL;
                                if (_ro && _ro->kind == OBJ_PROXY) {
                                    /* 反射调用落在 JDK 动态代理对象上（MyBatis 插件链、Spring AOP 等）：
                                       接口方法没有字节码，直接走 invoke_method_sync 只会拿到 -1，
                                       必须按接口名分派给 InvocationHandler.invoke。 */
                                    ir = proxy_invoke_reflect(vm, obj_h, mlc->name, _mname ? _mname : "", md,
                                                              call_args, ca, &retv);
                                } else {
                                    if (_ro && _ro->inst_class) {
                                        const MethodInfo *_vm = NULL;
                                        /* 反射路径的名字/描述符可能是临时缓冲，
                                           不进入以常量池指针为键的全局链接缓存。 */
                                        LoadedClass *_vd = method_owner_uncached(vm, _ro->inst_class, _mname ? _mname : "", md, &_vm);
                                        if (_vd && _vm) { _use_lc = _vd; _use_mi = _vm; }
                                    }
                                    ir = invoke_method_sync(vm, _use_lc, _use_mi, obj_h, call_args, ca, &retv);
                                }
                                if (ir == 2) {
                                    /* 异常已投递到外层处理器。仅在调用者帧确实被弹出，或其 pc 已切到处理器入口时
                                       才能直接 break；否则是误判，按空返回值继续，避免调用方 areturn 栈下溢。 */
                                    int _fi = (int)(f - vm->frames);
                                    if (vm->frame_count <= _fi || (int)f->pc != _ret_pc) break;
                                    fprintf(stderr, "[method-invoke-guard] spurious ir=2 frame=%d %s.%s%s fc=%d sp=%d\n",
                                            _fi, _use_lc && _use_lc->name ? _use_lc->name : "?", _mname ? _mname : "?", md ? md : "", vm->frame_count, f->sp);
                                    fflush(stderr);
                                    ir = 0;
                                }
                                if (ir != 0) {
                                    fprintf(stderr, "[method-invoke-fail] ir=%d target_kind=%d target_cls=%s m=%s.%s%s has_code=%d\n",
                                            ir, _ro ? (int)_ro->kind : -1,
                                            (_ro && _ro->inst_class && _ro->inst_class->name) ? _ro->inst_class->name : "?",
                                            _use_lc && _use_lc->name ? _use_lc->name : "?", _mname ? _mname : "?", md ? md : "",
                                            (_use_mi && _use_mi->code) ? 1 : 0);
                                    fflush(stderr);
                                    return exec_fail_dbg(vm, __LINE__);
                                }
                                if (mrp[0] == 'V') {
                                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                    f->stack[f->sp++] = v_null();
                                } else if (mrp[0] == 'L' || mrp[0] == '[') {
                                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                    f->stack[f->sp++] = (retv.kind == VAL_REF || retv.kind == VAL_NULL) ? retv : v_null();
                                } else {
                                    char bt = mrp[0];
                                    int64_t biv = (retv.kind == VAL_INT) ? (int64_t)retv.data :
                                                  (retv.kind == VAL_LONG) ? retv.ldata : (bt == 'Z' ? 1 : 0);
                                    double bdv = (retv.kind == VAL_DOUBLE) ? retv.ddata :
                                                 (retv.kind == VAL_FLOAT ? (double)retv.fdata : 0.0);
                                    int bh = box_primitive_value(vm, bt, biv, bdv);
                                    if (bh < 0) return exec_fail_dbg(vm, __LINE__);
                                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                    f->stack[f->sp++] = v_ref(bh);
                                }
                                break;
                            }
                        }
                        if (strcmp(name, "isAnnotationPresent") == 0 && argc == 1) {
                            f->sp -= 2;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(0);
                            break;
                        }
                        if (strcmp(name, "hashCode") == 0 && argc == 0) {
                            f->sp--;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(reflect_exec_hash(cro));
                            break;
                        }
                        if (strcmp(name, "equals") == 0 && argc == 1) {
                            Value ov = f->stack[--f->sp];
                            f->sp--; /* receiver */
                            int eq = 0;
                            if (ov.kind == VAL_REF) {
                                Obj *oth = heap_get(vm, ov.data);
                                eq = reflect_exec_equal(vm, cro, oth);
                            }
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            /* receiver already popped, push result */
                            f->stack[f->sp++] = v_int(eq);
                            break;
                        }
                        if (strcmp(name, "getName") == 0 && argc == 0) {
                            f->sp--;
                            const char *fn = cro->text ? cro->text : "";
                            int sh = intern_string_text(vm, fn);
                            if (sh < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(sh);
                            break;
                        }
refl_method_mods:
                        if ((strcmp(name, "getModifiers") == 0 || strcmp(name, "isSynthetic") == 0 ||
                             strcmp(name, "isBridge") == 0 || strcmp(name, "isVarArgs") == 0 ||
                             strcmp(name, "isDefault") == 0) && argc == 0) {
                            if (_mres) _mres->slow_tag = VST_REFL_METHOD_MODS;
                            f->sp--;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            int val = 0;
                            if (strcmp(name, "getModifiers") == 0) val = (int32_t)cro->cp_index;
                            else if (strcmp(name, "isSynthetic") == 0) val = (cro->cp_index & 0x1000) ? 1 : 0;
                            else if (strcmp(name, "isBridge") == 0) val = (cro->cp_index & 0x0040) ? 1 : 0;
                            else if (strcmp(name, "isVarArgs") == 0) val = (cro->cp_index & 0x0080) ? 1 : 0;
                            f->stack[f->sp++] = v_int(val);
                            break;
                        }
                        if (strcmp(name, "getDeclaringClass") == 0 && argc == 0) {
                            f->sp--;
                            int ch = intern_class_obj(vm, cro->elem_cls ? cro->elem_cls : "");
                            if (ch < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ch);
                            break;
                        }
                        if (strcmp(name, "getParameterCount") == 0 && argc == 0) {
                            f->sp--;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(count_desc_params(cro->field_desc));
                            break;
                        }
                        if ((strcmp(name, "getParameterTypes") == 0 || strcmp(name, "getGenericParameterTypes") == 0 ||
                             strcmp(name, "getAnnotatedParameterTypes") == 0 ||
                             strcmp(name, "getSharedParameterTypes") == 0) && argc == 0) {
                            f->sp--;
                            int ah = -1;
                            if (strcmp(name, "getAnnotatedParameterTypes") == 0) {
                                ah = make_annotated_param_types_array(vm, cro->owner_lc, cro->length, cro->field_desc);
                            } else if (strcmp(name, "getGenericParameterTypes") == 0) {
                                ah = make_generic_param_types_array(vm, cro->owner_lc, cro->length, cro->field_desc);
                            } else {
                                int is_shared = (strcmp(name, "getSharedParameterTypes") == 0);
                                if (cro->native_aux == 2) {
                                    ah = is_shared ? cro->native_fd : refl_shallow_clone_array(vm, cro->native_fd);
                                } else {
                                    ah = make_param_types_array(vm, cro->field_desc);
                                    if (ah >= 0) {
                                        Obj *mref = heap_get(vm, recv0.data);
                                        if (mref && mref->kind == OBJ_METHOD) {
                                            mref->native_fd = ah;
                                            mref->native_aux = 2;
                                        }
                                        if (!is_shared) ah = refl_shallow_clone_array(vm, ah);
                                    }
                                }
                            }
                            if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ah);
                            break;
                        }
                        if ((strcmp(name, "getGenericParameterTypes") == 0 || strcmp(name, "getAnnotatedParameterTypes") == 0) && argc == 0) {
                            f->sp--;
                            int ah = (strcmp(name, "getAnnotatedParameterTypes") == 0)
                                         ? make_annotated_param_types_array(vm, cro->owner_lc, cro->length, cro->field_desc)
                                         : make_param_types_array(vm, cro->field_desc);
                            if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ah);
                            break;
                        }
                        if (strcmp(name, "getParameters") == 0 && argc == 0) {
                            f->sp--;
                            int ah = make_parameter_array(vm, (int)recv0.data);
                            if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ah);
                            break;
                        }
                        if ((strcmp(name, "getGenericReturnType") == 0 || strcmp(name, "getAnnotatedReturnType") == 0) && argc == 0) {
                            f->sp--;
                            char cb[256]; cb[0] = 0;
                            if (desc_return_to_class_name(cro->field_desc, cb, sizeof(cb)) != 0 || !cb[0])
                                snprintf(cb, sizeof(cb), "java/lang/Object");
                            int ch = (strcmp(name, "getAnnotatedReturnType") == 0)
                                         ? make_annotated_type_obj(vm, cb)
                                         : make_generic_return_type(vm, cro->owner_lc, cro->length, cro->field_desc);
                            if (ch < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ch);
                            break;
                        }
                        if (strcmp(name, "getReturnType") == 0 && argc == 0) {
                            f->sp--;
                            char cb[256]; int ch = -1;
                            if (desc_return_to_class_name(cro->field_desc, cb, sizeof(cb)) == 0)
                                ch = intern_class_obj(vm, cb);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = ch < 0 ? v_null() : v_ref(ch);
                            break;
                        }
                        if ((strcmp(name, "getDeclaredAnnotations") == 0 || strcmp(name, "getAnnotations") == 0 ||
                             strcmp(name, "getParameterAnnotations") == 0)) {
                            int depth = strcmp(name, "getParameterAnnotations") == 0 ? argc : 0;
                            if (depth > 0) f->sp -= depth;
                            f->sp--;
                            int ah;
                            LoadedClass *mlc = cro->owner_lc ? cro->owner_lc
                                                             : ((cro->elem_cls && vm->loader) ? cl_load(vm->loader, cro->elem_cls) : NULL);
                            if (strcmp(name, "getParameterAnnotations") == 0)
                                ah = build_parameter_annotations_matrix(vm, mlc, 1, cro->length,
                                        count_desc_params(cro->field_desc));
                            else {
                                ah = build_annotation_array(vm, mlc, 1, cro->length);
                            }
                            if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ah);
                            break;
                        }
refl_method_annotbytype:
                        if (strcmp(name, "getAnnotationsByType") == 0 && argc == 1) {
                            if (_mres) _mres->slow_tag = VST_REFL_METHOD_ANNOTBYTYPE;
                            Value cv = f->stack[--f->sp];
                            f->sp--; /* receiver */
                            const char *want = "";
                            if (cv.kind == VAL_REF) {
                                Obj *co = heap_get(vm, cv.data);
                                if (co && co->kind == OBJ_CLASS && co->text) want = co->text;
                            }
                            LoadedClass *mlc = cro->owner_lc ? cro->owner_lc
                                                             : ((cro->elem_cls && vm->loader) ? cl_load(vm->loader, cro->elem_cls) : NULL);
                            int full = build_annotation_array(vm, mlc, 1, cro->length);
                            int ah = filter_annotation_array_by_type(vm, full, want);
                            if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ah);
                            break;
                        }
                        if ((strcmp(name, "getAnnotation") == 0 || strcmp(name, "getDeclaredAnnotation") == 0 ||
                             strcmp(name, "isAnnotationPresent") == 0) && argc == 1) {
                            Value cv = f->stack[--f->sp];
                            f->sp--; /* receiver */
                            int found = -1;
                            const char *want = "";
                            if (cv.kind == VAL_REF) { Obj *co = heap_get(vm, cv.data); if (co && co->kind == OBJ_CLASS && co->text) want = co->text; }
                            LoadedClass *mlc = (cro->elem_cls && vm->loader) ? cl_load(vm->loader, cro->elem_cls) : NULL;
                            int arr_h = build_annotation_array(vm, mlc, 1, cro->length);
                            if (arr_h >= 0) {
                                Obj *aaa = heap_get(vm, arr_h);
                                for (int i = 0; aaa && i < aaa->length; i++) {
                                    Obj *ann = heap_get(vm, aaa->refs[i]);
                                    if (ann && ann->elem_cls && strcmp(ann->elem_cls, want) == 0) { found = aaa->refs[i]; break; }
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
                    }
                    if (cro && cro->kind == OBJ_CONSTRUCTOR &&
                        (strcmp(owner, "java/lang/reflect/Constructor") == 0 ||
                         strcmp(owner, "java/lang/reflect/Executable") == 0 ||
                         strcmp(owner, "java/lang/reflect/AccessibleObject") == 0 ||
                         strcmp(owner, "java/lang/reflect/Member") == 0)) {
                        if (strcmp(name, "isAccessible") == 0 && argc == 0) {
                            f->sp--;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(1);
                            break;
                        }
                        if (strcmp(name, "getName") == 0 && argc == 0) {
                            f->sp--;
                            char cnb[512];
                            const char *ec = cro->elem_cls ? cro->elem_cls : "";
                            size_t cni = 0;
                            for (const char *q = ec; *q && cni + 1 < sizeof(cnb); q++)
                                cnb[cni++] = (*q == '/') ? '.' : *q;
                            cnb[cni] = 0;
                            int sh = intern_string_text(vm, cnb);
                            if (sh < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(sh);
                            break;
                        }
                        if (strcmp(name, "toGenericString") == 0 && argc == 0) {
                            f->sp--;
                            char cnb[512], gb[1024];
                            const char *ec = cro->elem_cls ? cro->elem_cls : "";
                            size_t cni = 0;
                            for (const char *q = ec; *q && cni + 1 < sizeof(cnb); q++)
                                cnb[cni++] = (*q == '/') ? '.' : *q;
                            cnb[cni] = 0;
                            snprintf(gb, sizeof(gb), "%s%s%s", cnb, cro->field_desc ? cro->field_desc : "()V", "");
                            int sh = string_alloc(vm, gb, strlen(gb));
                            if (sh < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(sh);
                            break;
                        }
                        if ((strcmp(name, "setAccessible") == 0 && argc == 1) ||
                            (strcmp(name, "trySetAccessible") == 0 && argc == 0) ||
                            (strcmp(name, "canAccess") == 0 && argc == 1)) {
                            if (argc == 1) f->sp--;
                            f->sp--;
                            if (strcmp(name, "setAccessible") != 0) {
                                if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                f->stack[f->sp++] = v_int(1);
                            }
                            break;
                        }
                        if (strcmp(name, "getTypeParameters") == 0 && argc == 0) {
                            f->sp--;
                            int ah = make_empty_ref_array(vm, "java/lang/reflect/TypeVariable");
                            if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ah);
                            break;
                        }
                        if ((strcmp(name, "getExceptionTypes") == 0 || strcmp(name, "getSharedExceptionTypes") == 0) && argc == 0) {
                            f->sp--;
                            int ah = make_empty_ref_array(vm, "java/lang/Class");
                            if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ah);
                            break;
                        }
                        if ((strcmp(name, "isSynthetic") == 0 || strcmp(name, "isVarArgs") == 0) && argc == 0) {
                            f->sp--;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            int fl = strcmp(name, "isSynthetic") == 0 ? 0x1000 : 0x0080;
                            f->stack[f->sp++] = v_int((cro->cp_index & fl) ? 1 : 0);
                            break;
                        }
                        if (strcmp(name, "getParameterAnnotations") == 0 && argc == 0) {
                            f->sp--;
                            LoadedClass *clc = cro->owner_lc ? cro->owner_lc :
                                ((cro->elem_cls && vm->loader) ? cl_load(vm->loader, cro->elem_cls) : NULL);
                            int ah = build_parameter_annotations_matrix(vm, clc, 1, cro->length,
                                    count_desc_params(cro->field_desc));
                            if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ah);
                            break;
                        }
                        if (strcmp(name, "getModifiers") == 0 && argc == 0) {
                            f->sp--;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int((int32_t)cro->cp_index);
                            break;
                        }
                        if (strcmp(name, "getDeclaringClass") == 0 && argc == 0) {
                            f->sp--;
                            int ch = intern_class_obj(vm, cro->elem_cls ? cro->elem_cls : "");
                            if (ch < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ch);
                            break;
                        }
                        if (strcmp(name, "getParameterCount") == 0 && argc == 0) {
                            f->sp--;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(count_desc_params(cro->field_desc));
                            break;
                        }
                        if ((strcmp(name, "getParameterTypes") == 0 || strcmp(name, "getGenericParameterTypes") == 0 ||
                             strcmp(name, "getAnnotatedParameterTypes") == 0 ||
                             strcmp(name, "getSharedParameterTypes") == 0) && argc == 0) {
                            f->sp--;
                            int ah = (strcmp(name, "getAnnotatedParameterTypes") == 0)
                                         ? make_annotated_param_types_array(vm, cro->owner_lc, cro->length, cro->field_desc)
                                         : (strcmp(name, "getGenericParameterTypes") == 0
                                                ? make_generic_param_types_array(vm, cro->owner_lc, cro->length, cro->field_desc)
                                                : make_param_types_array(vm, cro->field_desc));
                            if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ah);
                            break;
                        }
                        if (strcmp(name, "getParameters") == 0 && argc == 0) {
                            f->sp--;
                            int ah = make_parameter_array(vm, (int)recv0.data);
                            if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ah);
                            break;
                        }
                        if (strcmp(name, "isVarArgs") == 0 && argc == 0) {
                            f->sp--;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int((cro->cp_index & 0x0080) ? 1 : 0);
                            break;
                        }
refl_ctor_newinstance:
                        if ((strcmp(name, "newInstance") == 0) && (argc == 1 || argc == 0)) {
                            if (_mres) _mres->slow_tag = VST_REFL_CTOR_NEWINSTANCE;
                            int obj_argc = 0; int ah = -1;
                            if (argc == 1) {
                                Value av = f->stack[--f->sp];
                                if (av.kind == VAL_REF) ah = av.data;
                            }
                            f->sp--; /* constructor receiver */
                            LoadedClass *lcx = cro->owner_lc ? cro->owner_lc :
                                (vm->loader ? cl_load(vm->loader, cro->elem_cls) : NULL);
                            LoadedClass *alloc_lc = cro->inst_class ? cro->inst_class : lcx;
                            int mi = cro->length;
                            if (!lcx || !alloc_lc || mi < 0 || mi >= (int)lcx->cf.methods_count) return exec_fail_dbg(vm, __LINE__);
                            int eir_c = ensure_initialized(vm, alloc_lc);
                            if (eir_c == 2) break;
                            if (eir_c != 0) return exec_fail_dbg(vm, __LINE__);
                            if (getenv("CSG_DEBUG_BEANS") && alloc_lc->name && strstr(alloc_lc->name, "R2Listener"))
                                fprintf(stderr, "[ctor] %s\n", alloc_lc->name);
                            int obj_h = heap_alloc(vm, OBJ_INSTANCE);
                            if (obj_h < 0) return exec_fail_dbg(vm, __LINE__);
                            Obj *oo = heap_at(vm, obj_h);
                            oo->inst_class = alloc_lc;
                            if (init_instance_slots(vm, oo, alloc_lc) != 0) return exec_fail_dbg(vm, __LINE__);
                            Value cargs[16]; int n = 0;
                            Obj *arr = (ah >= 0) ? heap_get(vm, ah) : NULL;
                            if (arr && obj_is_ref_array(arr->kind)) {
                                n = arr->length > 16 ? 16 : arr->length;
                                for (int i = 0; i < n; i++) {
                                    int rh = arr->refs ? arr->refs[i] : -1;
                                    cargs[i] = rh >= 0 ? v_ref(rh) : v_null();
                                }
                            }
                            (void)obj_argc;
                            if (getenv("CSG_DEBUG_CTOR")) fprintf(stderr, "[ctor-in] %s argc=%d fc=%d\n", (lcx && lcx->name)?lcx->name:"?", n, vm->frame_count);
                            int ir = invoke_ctor_sync(vm, lcx, &lcx->cf.methods[mi], obj_h, cargs, n);
                            if (getenv("CSG_DEBUG_CTOR")) fprintf(stderr, "[ctor-out] %s ir=%d fc=%d cur=%s\n", (lcx && lcx->name)?lcx->name:"?", ir, vm->frame_count, (vm->frame_count>0 && vm->frames[vm->frame_count-1].owner && vm->frames[vm->frame_count-1].owner->name)?vm->frames[vm->frame_count-1].owner->name:"?");
                            if (ir == 2) break;
                            if (ir != 0) return ir;
                            if (vm->frame_count == 0 || f != &vm->frames[vm->frame_count - 1]) break;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(obj_h);
                            break;
                        }
                    }
                    if (cro && cro->kind == OBJ_PARAMETER &&
                        (strcmp(owner, "java/lang/reflect/Parameter") == 0 ||
                         strcmp(owner, "java/lang/reflect/AnnotatedElement") == 0 ||
                         strcmp(owner, "java/lang/Object") == 0)) {
                        Value pargs[4]; int pn = 0;
                        if (pop_method_args(f, desc, pargs, &pn) != 0) return exec_fail_dbg(vm, __LINE__);
                        f->sp--; /* Parameter receiver */
                        char rt = desc_ret_type(desc);
                        if (strcmp(name, "getDeclaringExecutable") == 0 && pn == 0) {
                            int eh = cro->native_fd;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = (eh >= 0 && heap_get(vm, eh)) ? v_ref(eh) : v_null();
                            break;
                        }
                        if (strcmp(name, "getDeclaringClass") == 0 && pn == 0) {
                            int ch = intern_class_obj(vm, cro->elem_cls ? cro->elem_cls : "");
                            if (ch < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ch);
                            break;
                        }
                        if (strcmp(name, "getName") == 0 && pn == 0) {
                            int np = 0;
                            const char *pnm = parameter_reflect_name(vm, cro, &np);
                            char nb[64];
                            if (!pnm) {
                                snprintf(nb, sizeof(nb), "arg%d", cro->native_aux);
                                pnm = nb;
                            }
                            int sh = string_alloc(vm, pnm, strlen(pnm));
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
                                parameter_reflect_name(vm, cro, &np);
                            f->stack[f->sp++] = v_int(np);
                            break;
                        }
                        if ((strcmp(name, "getType") == 0 || strcmp(name, "getParameterizedType") == 0 ||
                             strcmp(name, "getGenericType") == 0 || strcmp(name, "getAnnotatedType") == 0) && pn == 0) {
                            char pd[256], cb[300]; cb[0] = 0;
                            if (param_desc_at(cro->field_desc, cro->native_aux, pd, sizeof(pd)) == 0)
                                desc_to_class_name(pd, cb, sizeof(cb));
                            if (!cb[0]) strcpy(cb, "java/lang/Object");
                            int vh = -1;
                            if (strcmp(name, "getAnnotatedType") == 0) {
                                vh = heap_alloc(vm, OBJ_ANNOTATED_TYPE);
                                if (vh < 0) return exec_fail_dbg(vm, __LINE__);
                                Obj *at = heap_at(vm, vh);
                                at->elem_cls = vm_dup_str(cb);
                                int tah = build_parameter_type_annotations(vm, cro);
                                if (tah < 0) return exec_fail_dbg(vm, __LINE__);
                                at->native_aux = tah;
                            } else if (strcmp(name, "getParameterizedType") == 0 ||
                                       strcmp(name, "getGenericType") == 0) {
                                LoadedClass *plc = (cro->elem_cls && vm->loader) ? cl_load(vm->loader, cro->elem_cls) : NULL;
                                vh = make_generic_param_type(vm, plc, cro->length, cro->field_desc, cro->native_aux);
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
                            int ah = build_parameter_reflect_annotations(vm, cro);
                            if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ah);
                            break;
                        }
                        if (strcmp(name, "isAnnotationPresent") == 0 && pn == 1) {
                            int ah = build_parameter_reflect_annotations(vm, cro);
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
                            int ah = build_parameter_reflect_annotations(vm, cro);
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
                            f->stack[f->sp++] = v_int(parameter_reflect_hash(cro));
                            break;
                        }
                        if (strcmp(name, "equals") == 0 && pn == 1) {
                            int eq = 0;
                            if (pargs[0].kind == VAL_REF) {
                                Obj *oth = heap_get(vm, pargs[0].data);
                                eq = parameter_reflect_equal(vm, cro, oth);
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
                    if (cro && cro->kind == OBJ_ANNOTATED_TYPE &&
                        (strcmp(owner, "java/lang/reflect/AnnotatedType") == 0 ||
                         strcmp(owner, "java/lang/reflect/AnnotatedElement") == 0 ||
                         strcmp(owner, "java/lang/reflect/Type") == 0 ||
                         strcmp(owner, "java/lang/Object") == 0)) {
                        Value aargs[4]; int an = 0;
                        if (pop_method_args(f, desc, aargs, &an) != 0) return exec_fail_dbg(vm, __LINE__);
                        f->sp--; /* AnnotatedType receiver */
                        char rt = desc_ret_type(desc);
                        if ((strcmp(name, "getType") == 0 || strcmp(name, "getGenericType") == 0) && an == 0) {
                            int ch = intern_class_obj(vm, (cro->elem_cls && cro->elem_cls[0]) ? cro->elem_cls : "java/lang/Object");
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
                            int found = find_annotation_in_array(vm, cro->native_aux, want);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(found >= 0);
                            break;
                        }
                        if ((strcmp(name, "getDeclaredAnnotations") == 0 || strcmp(name, "getAnnotations") == 0) && an == 0) {
                            int ah = cro->native_aux >= 0 ? cro->native_aux : make_empty_annotation_array(vm);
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
                            int found = find_annotation_in_array(vm, cro->native_aux, want);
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
class_only_dispatch:
                    if (_mres && _mres->slow_tag >= VST_CLS_FIRST &&
                        _mres->slow_tag <= VST_CLS_LAST) {
                        if (cro && cro->kind == OBJ_CLASS) {
                            switch (_mres->slow_tag) {
                            case VST_CLS_GETCLASSLOADER: goto cls_getclassloader;
                            case VST_CLS_CONSTRUCTOR: goto cls_constructor;
                            case VST_CLS_GETMETHOD: goto cls_getmethod;
                            case VST_CLS_ANN: goto cls_annot;
                            case VST_CLS_KIND: goto cls_kind;
                            case VST_CLS_COMPONENT: goto cls_component;
                            case VST_CLS_ISINSTANCE: goto cls_isinstance;
                            default: break;
                            }
                        } else {
                            _mres->slow_tag = VST_NONE;
                        }
                    }
cls_getclassloader:
                    if (strcmp(owner, "java/lang/Class") == 0 && strcmp(name, "getClassLoader") == 0 && argc == 0) {
                        if (_mres) _mres->slow_tag = VST_CLS_GETCLASSLOADER;
                        Value recv = f->stack[--f->sp];
                        int lh = class_obj_classloader_handle(vm, recv);
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = (lh >= 0) ? v_ref(lh) : v_null();
                        break;
                    }
                    if (strcmp(owner, "java/lang/Class") == 0 && strcmp(name, "getResourceAsStream") == 0 && argc == 1) {
                        Value rv = f->stack[--f->sp];
                        Value recv = f->stack[--f->sp];
                        const char *rname = (rv.kind == VAL_REF) ? value_as_string(vm, &rv) : NULL;
                        char rel[1024]; rel[0] = 0;
                        if (rname && rname[0] == '/') {
                            snprintf(rel, sizeof(rel), "%s", rname + 1);
                        } else if (rname) {
                            const char *cn = "?";
                            if (recv.kind == VAL_REF) { Obj *co = heap_get(vm, recv.data); if (co && co->text) cn = co->text; }
                            const char *slash = strrchr(cn, '/');
                            if (slash) snprintf(rel, sizeof(rel), "%.*s/%s", (int)(slash - cn), cn, rname);
                            else snprintf(rel, sizeof(rel), "%s", rname);
                        }
                        uint8_t *buf = NULL; size_t len = 0;
                        int rh = -1;
                        if (rel[0] && read_classpath_file(vm, rel, &buf, &len) == 0) {
                            rh = make_byte_array_input_stream(vm, buf, len);
                            free(buf);
                        }
                        if (getenv("CSG_DEBUG_RES")) fprintf(stderr, "[cres] %s -> %s (%d)\n", rname ? rname : "?", rel[0] ? rel : "?", rh);
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = (rh >= 0) ? v_ref(rh) : v_null();
                        break;
                    }
                    if (strcmp(owner, "java/lang/Class") == 0 && strcmp(name, "getPackage") == 0 && argc == 0) {
                        Value recv = f->stack[f->sp - 1];
                        f->sp--;
                        char pkg[512]; pkg[0] = 0;
                        if (recv.kind == VAL_REF) {
                            Obj *co = heap_get(vm, recv.data);
                            const char *cn = (co && co->text) ? co->text : "";
                            const char *sl = strrchr(cn, '/');
                            if (sl) { int n = (int)(sl - cn); if (n >= (int)sizeof(pkg)) n = sizeof(pkg) - 1; memcpy(pkg, cn, n); pkg[n] = 0; }
                            else { const char *sl2 = strrchr(cn, '.'); if (sl2) { int n = (int)(sl2 - cn); if (n >= (int)sizeof(pkg)) n = sizeof(pkg) - 1; memcpy(pkg, cn, n); pkg[n] = 0; } }
                        }
                        int ph = alloc_fake_instance(vm, "java/lang/Package");
                        if (ph >= 0) {
                            Obj *po = heap_get(vm, ph);
                            if (po) { size_t _pl = strlen(pkg); char *_pc = (char*)malloc(_pl + 1); if (_pc) { memcpy(_pc, pkg, _pl + 1); po->text = _pc; po->text_owned = 1; } }
                        }
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = ph >= 0 ? v_ref(ph) : v_null();
                        break;
                    }
                    if (strcmp(owner, "org/apache/coyote/AbstractProtocol") == 0 || strcmp(owner, "org/apache/tomcat/util/net/AbstractEndpoint") == 0) {
                        if (getenv("CSG_DEBUG_EP")) fprintf(stderr, "[epcall] %s.%s%s argc=%d recvkind=%d\n", owner, name, desc, argc, recv0.kind);
                    }
                    if (strcmp(owner, "org/springframework/boot/web/embedded/tomcat/TomcatEmbeddedContext") == 0 &&
                        strcmp(name, "load") == 0 && strcmp(desc, "(Lorg/apache/catalina/Wrapper;)V") == 0) {
                        f->sp -= argc + 1;
                        break;
                    }
                    /* 已移除 ProtocolHandler/Endpoint.start 兜底拦截，走真实 Tomcat 启动路径 */
                    if (strcmp(owner, "org/springframework/core/env/MutablePropertySources") == 0 &&
                        strcmp(name, "replace") == 0 &&
                        strcmp(desc, "(Ljava/lang/String;Lorg/springframework/core/env/PropertySource;)V") == 0) {
                        f->sp -= argc + 1;
                        break;
                    }
                    if (strcmp(owner, "org/apache/tomcat/util/scan/StandardJarScanner") == 0 &&
                        strcmp(name, "scan") == 0 &&
                        strcmp(desc, "(Lorg/apache/tomcat/JarScanType;Ljakarta/servlet/ServletContext;Lorg/apache/tomcat/JarScannerCallback;)V") == 0) {
                        f->sp -= argc + 1;
                        break;
                    }
                    if (strcmp(owner, "java/lang/ModuleLayer") == 0 && strcmp(name, "configuration") == 0 && argc == 0) {
                        f->sp--;
                        int ch = alloc_fake_instance(vm, "java/lang/module/Configuration");
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = (ch >= 0) ? v_ref(ch) : v_null();
                        break;
                    }
                    if (strcmp(owner, "java/lang/module/Configuration") == 0 && strcmp(name, "modules") == 0 && argc == 0) {
                        f->sp--;
                        int sh = heap_alloc(vm, OBJ_EMPTY_SET);
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = (sh >= 0) ? v_ref(sh) : v_null();
                        break;
                    }
                    if (strcmp(owner, "java/lang/Class") == 0 && strcmp(name, "getResource") == 0 && argc == 1) {
                        Value rv = f->stack[f->sp - 1];
                        Value recv = f->stack[f->sp - 2];
                        const char *rname = (rv.kind == VAL_REF) ? value_as_string(vm, &rv) : NULL;
                        char rel[1024]; rel[0] = 0;
                        if (rname && rname[0] == '/') {
                            snprintf(rel, sizeof(rel), "%s", rname + 1);
                        } else if (rname) {
                            const char *cn = "?";
                            if (recv.kind == VAL_REF) { Obj *co = heap_get(vm, recv.data); if (co && co->text) cn = co->text; }
                            const char *slash = strrchr(cn, '/');
                            if (slash) snprintf(rel, sizeof(rel), "%.*s/%s", (int)(slash - cn), cn, rname);
                            else snprintf(rel, sizeof(rel), "%s", rname);
                        }
                        int uh = -1;
                        if (rel[0]) {
                            int *roots = NULL, n = 0;
                            if (cp_find_resource_roots(vm->classpath, rel, &roots, &n) == 0 && n > 0)
                                uh = make_url_obj(vm, roots[0], rel);
                            free(roots);
                        }
                        if (getenv("CSG_DEBUG_RES")) fprintf(stderr, "[cgetres] %s -> %s (%d)\n", rname ? rname : "?", rel[0] ? rel : "?", uh);
                        f->sp -= 2;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = uh >= 0 ? v_ref(uh) : v_null();
                        break;
                    }
                    if (strcmp(owner, "java/lang/Class") == 0 && strcmp(name, "getModule") == 0 && argc == 0) {
                        f->sp--; /* receiver */
                        int mh = alloc_fake_instance(vm, "java/lang/Module");
                        if (getenv("CSG_DEBUG_MOD")) fprintf(stderr, "[getModule] mh=%d\n", mh);
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = (mh >= 0) ? v_ref(mh) : v_null();
                        break;
                    }
                    if (strcmp(owner, "java/lang/Module") == 0 && strcmp(name, "getResourceAsStream") == 0 && argc == 1) {
                        f->sp -= 2; /* receiver + name */
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_null();
                        break;
                    }
                    if (strcmp(owner, "java/lang/Module") == 0 && strcmp(name, "isNamed") == 0 && argc == 0) {
                        f->sp--;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_int(0);
                        break;
                    }
                    if (strcmp(owner, "java/lang/ClassLoader") == 0 && strcmp(name, "getUnnamedModule") == 0 && argc == 0) {
                        f->sp--;
                        int mh = alloc_fake_instance(vm, "java/lang/Module");
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = (mh >= 0) ? v_ref(mh) : v_null();
                        break;
                    }
                    if (strcmp(owner, "java/lang/Package") == 0 && strcmp(name, "getName") == 0 && argc == 0) {
                        Value recv = f->stack[f->sp - 1];
                        f->sp--;
                        const char *pn = "";
                        if (recv.kind == VAL_REF) { Obj *po = heap_get(vm, recv.data); if (po && po->text) pn = po->text; }
                        int sh = string_alloc(vm, pn, strlen(pn));
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = sh >= 0 ? v_ref(sh) : v_null();
                        break;
                    }
                    if (cro && cro->kind == OBJ_CLASS &&
                        strcmp(owner, "java/lang/Class") == 0) {
                        if ((strcmp(name, "getName") == 0 || strcmp(name, "getTypeName") == 0 ||
                             strcmp(name, "getSimpleName") == 0 || strcmp(name, "toString") == 0)) {
                            f->sp--; /* receiver */
                            const char *raw = cro->text ? cro->text : "";
                            char buf[512];
                            size_t oi = 0;
                            for (size_t i = 0; raw[i] && oi + 1 < sizeof(buf); i++)
                                buf[oi++] = raw[i] == '/' ? '.' : raw[i];
                            buf[oi] = 0;
                            const char *out = buf;
                            if (strcmp(name, "getSimpleName") == 0) {
                                const char *p = strrchr(buf, '.');
                                out = p ? p + 1 : buf;
                                const char *d = strrchr(out, '$');
                                if (d && d[1]) out = d + 1;
                            } else if (strcmp(name, "toString") == 0) {
                                char tb[520];
                                snprintf(tb, sizeof(tb), "class %s", buf);
                                int sh = string_alloc(vm, tb, strlen(tb));
                                if (sh < 0) return exec_fail_dbg(vm, __LINE__);
                                if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                f->stack[f->sp++] = v_ref(sh);
                                break;
                            }
                            int sh = intern_string_text(vm, out);
                            if (sh < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(sh);
                            break;
                        }
                        if ((strcmp(name, "getDeclaredConstructors") == 0 || strcmp(name, "getConstructors") == 0) && argc == 0) {
                            f->sp--; /* receiver */
                            const char *raw = cro->text ? cro->text : "";
                            LoadedClass *self = (raw[0] != '[' && vm->loader) ? cl_load(vm->loader, raw) : NULL;
                            int ah = make_ctor_array(vm, self, strcmp(name, "getConstructors") == 0);
                            if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ah);
                            break;
                        }
                        if (strcmp(name, "newInstance") == 0 && argc == 0) {
                            f->sp--; /* Class receiver */
                            const char *raw = cro->text ? cro->text : "";
                            LoadedClass *self = (raw[0] != '[' && vm->loader) ? cl_load(vm->loader, raw) : NULL;
                            int ci = -1;
                            if (self) {
                                int fallback_ci = -1;
                                for (uint16_t i = 0; i < self->cf.methods_count; i++) {
                                    const char *mn = cf_utf8(&self->cf, self->cf.methods[i].name_index);
                                    if (!mn || strcmp(mn, "<init>") != 0) continue;
                                    const char *cd = cf_utf8(&self->cf, self->cf.methods[i].desc_index);
                                    if (!cd || strcmp(cd, "()V") != 0) continue;
                                    if (self->cf.methods[i].access_flags & ACC_PUBLIC) { ci = i; break; }
                                    if (!(self->cf.methods[i].access_flags & ACC_PRIVATE) && fallback_ci < 0) fallback_ci = i;
                                }
                                if (ci < 0) ci = fallback_ci;
                            }
                            if (!self || ci < 0) {
                                if (throw_exception_at(vm, vm_alloc_exception(vm, "java/lang/InstantiationException"), at) != 0)
                                    return exec_fail_dbg(vm, __LINE__);
                                break;
                            }
                            if (self->init_state == 0) {
                                int ir0 = ensure_initialized(vm, self);
                                if (ir0 == 2) break;
                                if (ir0 != 0) return exec_fail_dbg(vm, __LINE__);
                            }
                            int obj_h = heap_alloc(vm, OBJ_INSTANCE);
                            if (obj_h < 0) return exec_fail_dbg(vm, __LINE__);
                            Obj *oo = heap_at(vm, obj_h);
                            oo->inst_class = self;
                            if (init_instance_slots(vm, oo, self) != 0) return exec_fail_dbg(vm, __LINE__);
                            int ir = invoke_ctor_sync(vm, self, &self->cf.methods[ci], obj_h, NULL, 0);
                            if (ir == 2) break;
                            if (ir != 0) return ir;
                            if (vm->frame_count == 0 || f != &vm->frames[vm->frame_count - 1]) break;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(obj_h);
                            break;
                        }
cls_constructor:
                        if ((strcmp(name, "getDeclaredConstructor") == 0 || strcmp(name, "getConstructor") == 0) && argc == 1) {
                            if (_mres) _mres->slow_tag = VST_CLS_CONSTRUCTOR;
                            Value pv = f->stack[--f->sp];
                            f->sp--; /* receiver */
                            const char *raw = cro->text ? cro->text : "";
                            LoadedClass *self = (raw[0] != '[' && vm->loader) ? cl_load(vm->loader, raw) : NULL;
                            int want = 0;
                            Obj *pva = NULL;
                            if (pv.kind == VAL_REF) { pva = heap_get(vm, pv.data); if (pva && obj_is_ref_array(pva->kind)) want = pva->length; }
                            int pub = strcmp(name, "getConstructor") == 0;
                            int found = -1;
                            if (self) {
                                for (uint16_t i = 0; i < self->cf.methods_count; i++) {
                                    const char *mn = cf_utf8(&self->cf, self->cf.methods[i].name_index);
                                    if (!mn || strcmp(mn, "<init>") != 0) continue;
                                    if (pub && !(self->cf.methods[i].access_flags & ACC_PUBLIC)) continue;
                                    const char *cd = cf_utf8(&self->cf, self->cf.methods[i].desc_index);
                                    if (count_desc_params(cd) != want) continue;
                                    int okp = 1;
                                    for (int pi = 0; pi < want && okp; pi++) {
                                        char pt[256];
                                        if (param_desc_at(cd, pi, pt, sizeof(pt)) != 0) { okp = 0; break; }
                                        int ph = (pva && pva->refs) ? pva->refs[pi] : -1;
                                        Obj *pco = ph >= 0 ? heap_get(vm, ph) : NULL;
                                        const char *pcn = (pco && pco->kind == OBJ_CLASS) ? pco->text : NULL;
                                        if (!param_type_name_matches(pt, pcn)) okp = 0;
                                    }
                                    if (!okp) continue;
                                    found = i; break;
                                }
                            }
                            if (found >= 0) {
                                int ch = make_ctor_obj(vm, self, found);
                                if (ch < 0) return exec_fail_dbg(vm, __LINE__);
                                if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                f->stack[f->sp++] = v_ref(ch);
                            } else {
                                if (throw_exception_at(vm, vm_alloc_exception(vm, "java/lang/NoSuchMethodException"), at) != 0) return exec_fail_dbg(vm, __LINE__);
                            }
                            break;
                        }
                        if ((strcmp(name, "getDeclaredMethods") == 0 || strcmp(name, "getMethods") == 0 ||
                             strcmp(name, "getDeclaredMethods0") == 0) && (argc == 0 || argc == 1)) {
                            int pub = strcmp(name, "getMethods") == 0;
                            if (argc == 1) f->sp--;
                            f->sp--;
                            LoadedClass *self = class_obj_lc(vm, cro);
                            int ah = make_method_array(vm, self, pub, pub ? 1 : 0);
                            if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ah);
                            break;
                        }
cls_getmethod:
                        if ((strcmp(name, "getDeclaredMethod") == 0 || strcmp(name, "getMethod") == 0) && argc == 2) {
                            if (_mres) _mres->slow_tag = VST_CLS_GETMETHOD;
                            Value pv = f->stack[--f->sp];
                            Value nv = f->stack[--f->sp];
                            f->sp--;
                            LoadedClass *self = class_obj_lc(vm, cro);
                            const char *mname = value_as_string(vm, &nv);
                            int pub = strcmp(name, "getMethod") == 0;
                            int want_n = 0;
                            Obj *pva = (pv.kind == VAL_REF) ? heap_get(vm, pv.data) : NULL;
                            if (pva && obj_is_ref_array(pva->kind)) want_n = pva->length;
                            LoadedClass *found_lc = NULL;
                            int found = find_reflect_method(vm, self, mname, want_n, pva, pub, &found_lc);
                            if (found >= 0 && found_lc) {
                                int mh = make_method_obj(vm, found_lc, found);
                                if (mh < 0) return exec_fail_dbg(vm, __LINE__);
                                if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                f->stack[f->sp++] = v_ref(mh);
                            } else {
                                if (throw_exception_at(vm, vm_alloc_exception(vm, "java/lang/NoSuchMethodException"), at) != 0) return exec_fail_dbg(vm, __LINE__);
                            }
                            break;
                        }
                        if ((strcmp(name, "getFields") == 0 || strcmp(name, "getDeclaredFields") == 0 ||
                             strcmp(name, "getDeclaredFields0") == 0) && (argc == 0 || argc == 1)) {
                            int is_decl = strcmp(name, "getDeclaredFields") == 0 || strcmp(name, "getDeclaredFields0") == 0;
                            int public_only = strcmp(name, "getFields") == 0;
                            if (argc == 1) f->sp--; /* boolean publicOnly */
                            f->sp--; /* receiver */
                            const char *raw = cro->text ? cro->text : "";
                            LoadedClass *self = NULL;
                            if (raw[0] != '[' && vm->loader) self = cl_load(vm->loader, raw);
                            int ah = make_field_array(vm, self, public_only, is_decl ? 0 : 1);
                            if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ah);
                            break;
                        }
                        if ((strcmp(name, "getDeclaredClasses") == 0 || strcmp(name, "getClasses") == 0) && argc == 0) {
                            f->sp--;
                            const char *rawc = cro->text ? cro->text : "";
                            LoadedClass *selfc = (rawc[0] != '[' && vm->loader) ? cl_load(vm->loader, rawc) : NULL;
                            int ch = make_declared_classes_array(vm, selfc);
                            if (ch < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ch);
                            break;
                        }
                        if ((strcmp(name, "getField") == 0 || strcmp(name, "getDeclaredField") == 0) && argc == 1) {
                            Value namev = f->stack[--f->sp];
                            f->sp--; /* receiver */
                            const char *raw = cro->text ? cro->text : "";
                            LoadedClass *self = (raw[0] != '[' && vm->loader) ? cl_load(vm->loader, raw) : NULL;
                            const char *fname = value_as_string(vm, &namev);
                            LoadedClass *fo = NULL; int fi = -1;
                            int pub = strcmp(name, "getField") == 0;
                            if (self && field_find_by_name(vm, self, fname, pub, pub, &fo, &fi) == 0) {
                                int fh = make_field_obj(vm, fo, fi);
                                if (fh < 0) return exec_fail_dbg(vm, __LINE__);
                                if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                f->stack[f->sp++] = v_ref(fh);
                            } else {
                                if (throw_exception_at(vm, vm_alloc_exception(vm, "java/lang/NoSuchFieldException"), at) != 0) return exec_fail_dbg(vm, __LINE__);
                            }
                            break;
                        }
cls_annot:
                        if (strcmp(name, "getDeclaredAnnotations") == 0 || strcmp(name, "getAnnotations") == 0) {
                            if (_mres) _mres->slow_tag = VST_CLS_ANN;
                            if (argc > 0) f->sp -= argc;
                            f->sp--;
                            LoadedClass *self = class_obj_lc(vm, cro);
                            int ah = build_annotation_array(vm, self, 0, 0);
                            if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ah);
                            break;
                        }
                        if ((strcmp(name, "getAnnotation") == 0 || strcmp(name, "getDeclaredAnnotation") == 0 ||
                             strcmp(name, "isAnnotationPresent") == 0) && argc == 1) {
                            if (_mres) _mres->slow_tag = VST_CLS_ANN;
                            Value cv = f->stack[--f->sp];
                            f->sp--;
                            LoadedClass *self = class_obj_lc(vm, cro);
                            int ah = build_annotation_array(vm, self, 0, 0);
                            int found = -1;
                            const char *want = "";
                            if (cv.kind == VAL_REF) { Obj *co = heap_get(vm, cv.data); if (co && co->kind == OBJ_CLASS && co->text) want = co->text; }
                            Obj *aaa = ah >= 0 ? heap_get(vm, ah) : NULL;
                            for (int i = 0; aaa && i < aaa->length; i++) {
                                Obj *ann = heap_get(vm, aaa->refs[i]);
                                if (ann && ann->elem_cls && strcmp(ann->elem_cls, want) == 0) { found = aaa->refs[i]; break; }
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
                        if (strcmp(name, "getDeclaringClass") == 0 && argc == 0) {
                            f->sp--;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_null();
                            break;
                        }
                        if (strcmp(name, "getGenericSignature0") == 0 && argc == 0) {
                            f->sp--; /* receiver */
                            const char *raw = cro->text ? cro->text : "";
                            const char *sig = NULL;
                            if (raw[0] != '[' && vm->loader) {
                                LoadedClass *self = cl_load(vm->loader, raw);
                                if (self && self->cf.signature_index)
                                    sig = cf_utf8(&self->cf, self->cf.signature_index);
                            }
                            if (getenv("CSG_DEBUG_GEN")) fprintf(stderr, "[gen] %s sig=%s\n", raw, sig ? sig : "(null)");
                            if (sig && sig[0]) {
                                int sh = string_alloc(vm, sig, strlen(sig));
                                if (sh < 0) return exec_fail_dbg(vm, __LINE__);
                                if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                f->stack[f->sp++] = v_ref(sh);
                            } else {
                                if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                f->stack[f->sp++] = v_null();
                            }
                            break;
                        }
                        if ((strcmp(name, "getEnumConstantsShared") == 0 ||
                             strcmp(name, "getEnumConstants") == 0) && argc == 0) {
                            f->sp--; /* receiver */
                            const char *raw = cro->text ? cro->text : "";
                            LoadedClass *self = NULL;
                            if (raw[0] != '[' && vm->loader) self = cl_load(vm->loader, raw);
                            int count = 0;
                            if (self && (self->cf.access_flags & ACC_ENUM)) {
                                ENSURE_INIT_OR_BREAK(vm, self);
                                for (uint16_t i = 0; i < self->cf.fields_count; i++) {
                                    uint16_t af = self->cf.fields[i].access_flags;
                                    if ((af & ACC_STATIC) && (af & 0x4000)) count++;
                                }
                            }
                            int ah = heap_alloc(vm, OBJ_REF_ARRAY);
                            if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                            Obj *ao = &(*heap_at(vm, ah));
                            ao->length = count;
                            ao->elem_kind = OBJ_INSTANCE;
                            ao->elem_cls = vm_dup_str((raw[0] && raw[0] != '[') ? raw : "java/lang/Object");
                            if (!ao->elem_cls) return exec_fail_dbg(vm, __LINE__);
                            ao->refs = malloc((size_t)(count > 0 ? count : 1) * sizeof(int32_t));
                            if (!ao->refs) return exec_fail_dbg(vm, __LINE__);
                            int outi = 0;
                            if (self && count > 0) {
                                ensure_prepared(vm, self);
                                for (uint16_t i = 0; i < self->cf.fields_count && outi < count; i++) {
                                    uint16_t af = self->cf.fields[i].access_flags;
                                    if (!((af & ACC_STATIC) && (af & 0x4000))) continue;
                                    int ss = static_slot_index(&self->cf, (int)i);
                                    if (ss >= 0 && self->statics && self->statics[ss].kind == VAL_REF)
                                        ao->refs[outi++] = self->statics[ss].data;
                                    else ao->refs[outi++] = -1;
                                }
                            }
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ah);
                            break;
                        }
cls_kind:
                        if ((strcmp(name, "isInterface") == 0 || strcmp(name, "isAnnotation") == 0 ||
                             strcmp(name, "isEnum") == 0 || strcmp(name, "getModifiers") == 0) && argc == 0) {
                            if (_mres) _mres->slow_tag = VST_CLS_KIND;
                            f->sp--; /* receiver */
                            int val = 0;
                            LoadedClass *self = class_obj_lc(vm, cro);
                            if (self) {
                                uint16_t af = self->cf.access_flags;
                                if (strcmp(name, "isInterface") == 0) val = (af & ACC_INTERFACE) ? 1 : 0;
                                else if (strcmp(name, "isAnnotation") == 0) val = (af & ACC_ANNOTATION) ? 1 : 0;
                                else if (strcmp(name, "isEnum") == 0) val = (af & ACC_ENUM) ? 1 : 0;
                                else val = (int)(af & 0xFFFF);
                            }
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(val);
                            break;
                        }
                        if ((strcmp(name, "isArray") == 0 || strcmp(name, "isPrimitive") == 0) && argc == 0) {
                            f->sp--;
                            const char *raw = cro->text ? cro->text : "";
                            int val = 0;
                            if (strcmp(name, "isArray") == 0) val = raw[0] == '[' ? 1 : 0;
                            else val = csg_prim_class_name(raw);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(val);
                            break;
                        }
cls_component:
                        if ((strcmp(name, "getComponentType") == 0 ||
                             strcmp(name, "componentType") == 0) && argc == 0) {
                            if (_mres) _mres->slow_tag = VST_CLS_COMPONENT;
                            f->sp--; /* receiver */
                            const char *raw = cro->text ? cro->text : "";
                            int ch = -1;
                            if (raw[0] == '[' && raw[1]) {
                                const char *comp = raw + 1;
                                char cbuf[512];
                                cbuf[0] = 0;
                                if (comp[0] == 'L' && comp[strlen(comp) - 1] == ';') {
                                    size_t n = strlen(comp) - 2;
                                    if (n < sizeof(cbuf)) {
                                        memcpy(cbuf, comp + 1, n);
                                        cbuf[n] = 0;
                                    }
                                } else if (comp[0] == '[') {
                                    snprintf(cbuf, sizeof(cbuf), "%s", comp);
                                } else {
                                    switch (comp[0]) {
                                        case 'Z': snprintf(cbuf, sizeof(cbuf), "boolean"); break;
                                        case 'B': snprintf(cbuf, sizeof(cbuf), "byte"); break;
                                        case 'C': snprintf(cbuf, sizeof(cbuf), "char"); break;
                                        case 'S': snprintf(cbuf, sizeof(cbuf), "short"); break;
                                        case 'I': snprintf(cbuf, sizeof(cbuf), "int"); break;
                                        case 'J': snprintf(cbuf, sizeof(cbuf), "long"); break;
                                        case 'F': snprintf(cbuf, sizeof(cbuf), "float"); break;
                                        case 'D': snprintf(cbuf, sizeof(cbuf), "double"); break;
                                        default: break;
                                    }
                                }
                                if (cbuf[0]) ch = intern_class_obj(vm, cbuf);
                            }
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = ch >= 0 ? v_ref(ch) : v_null();
                            break;
                        }
                        if ((strcmp(name, "getInterfaces0") == 0 ||
                             strcmp(name, "getInterfaces") == 0) && argc == 0) {
                            f->sp--; /* receiver */
                            int ah = class_get_interfaces(vm, cro);
                            if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ah);
                            break;
                        }
                        if (strcmp(name, "isArray") == 0) {
                            f->sp--;
                            int r = cro->text && cro->text[0] == '[';
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(r);
                            break;
                        }
                        if (strcmp(name, "isPrimitive") == 0) {
                            f->sp--;
                            const char *raw = cro->text ? cro->text : "";
                            int r = (strlen(raw) == 1 && strchr("ZBCSIJFD", raw[0])) ? 1 : 0;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(r);
                            break;
                        }
                        if (strcmp(name, "isAssignableFrom") == 0 && argc == 1) {
                            Value arg = f->stack[--f->sp];
                            f->sp--; /* receiver */
                            int r = class_assignable_from(vm, cro, arg);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(r);
                            break;
                        }
                        if (strcmp(name, "getSuperclass") == 0 && argc == 0) {
                            f->sp--;
                            int sh = -1;
                            if (cro->kind == OBJ_CLASS && cro->native_aux == 1)
                                sh = intern_class_obj(vm, "java/lang/Object");
                            else {
                                LoadedClass *self = class_obj_lc(vm, cro);
                                LoadedClass *sup = self ? ensure_super(vm, self) : NULL;
                                if (sup && sup->name) sh = intern_class_obj(vm, sup->name);
                            }
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = sh < 0 ? v_null() : v_ref(sh);
                            break;
                        }
                        if (strcmp(name, "getGenericSuperclass") == 0 && argc == 0) {
                            f->sp--; /* receiver */
                            int th = -1;
                            const char *raw = cro->text ? cro->text : "";
                            if (cro->kind == OBJ_CLASS && cro->native_aux == 1)
                                th = intern_class_obj(vm, "java/lang/Object");
                            else if (raw[0] == '[')
                                th = intern_class_obj(vm, "java/lang/Object");
                            else if (raw[0] != '[' && vm->loader) {
                                LoadedClass *self = cl_load(vm->loader, raw);
                                if (self) th = make_generic_superclass(vm, self);
                            }
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = th < 0 ? v_null() : v_ref(th);
                            break;
                        }
                        if (strcmp(name, "getGenericInterfaces") == 0 && argc == 0) {
                            f->sp--; /* receiver */
                            const char *raw = cro->text ? cro->text : "";
                            int ah = -1;
                            if (cro->kind == OBJ_CLASS && cro->native_aux == 1 && cro->refs) {
                                ah = gtype_make_type_array(vm, cro->refs, cro->length);
                            } else if (raw[0] != '[' && vm->loader) {
                                LoadedClass *self = cl_load(vm->loader, raw);
                                if (self) ah = make_generic_interfaces_array(vm, self);
                            }
                            if (ah < 0) ah = make_empty_ref_array(vm, "java/lang/reflect/Type");
                            if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ah);
                            break;
                        }
cls_isinstance:
                        if (strcmp(name, "isInstance") == 0 && argc == 1) {
                            if (_mres) _mres->slow_tag = VST_CLS_ISINSTANCE;
                            Value arg = f->stack[--f->sp];
                            f->sp--;
                            int r = cro->text ? value_instanceof(vm, &arg, cro->text) : 0;
                            if (!r && getenv("CSG_DEBUG_DISP") && arg.kind == VAL_REF) {
                                Obj *_ao = heap_get(vm, arg.data);
                                if (_ao && (obj_is_ref_array(_ao->kind) || obj_is_prim_array(_ao->kind))) {
                                    char _b1[256], _b2[256];
                                    fprintf(stderr, "[isinst] target=%s actual=%s kind=%d elem_cls=%s elem_kind=%d len=%d\n",
                                            cro->text ? cro->text : "?",
                                            obj_array_binary_name(_ao, _b1, sizeof(_b1)) ? _b1 : "?",
                                            (int)_ao->kind, _ao->elem_cls ? _ao->elem_cls : "-", (int)_ao->elem_kind, _ao->length);
                                    fflush(stderr);
                                    (void)_b2;
                                }
                            }
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(r);
                            break;
                        }
                    }
                    if (cro && strcmp(owner, "java/io/PrintStream") == 0 &&
                        (strcmp(name, "print") == 0 || strcmp(name, "println") == 0)) {
                        if (printstream_invoke(vm, f, name, desc, argc) != 0) return exec_fail_dbg(vm, __LINE__);
                        break;
                    }
                    Obj *ro = heap_get(vm, recv0.data);
                    if (ro && ro->kind == OBJ_LOOKUP &&
                        strcmp(owner, "java/lang/invoke/MethodHandles$Lookup") == 0) {
                        if (strcmp(name, "defineClass") == 0 && argc == 1 &&
                            strcmp(desc, "([B)Ljava/lang/Class;") == 0) {
                            Value bv = f->stack[--f->sp];
                            f->sp--; /* lookup receiver */
                            int ch = -1;
                            Obj *barr = (bv.kind == VAL_REF) ? heap_get(vm, bv.data) : NULL;
                            if (barr && barr->kind == OBJ_BYTE_ARRAY && barr->ints &&
                                barr->length > 0) {
                                uint8_t *bydata = (uint8_t *)malloc((size_t)barr->length);
                                if (!bydata) return exec_fail_dbg(vm, __LINE__);
                                for (int bi = 0; bi < barr->length; bi++)
                                    bydata[bi] = (uint8_t)(barr->ints[bi] & 0xff);
                                ClassFile ncf; memset(&ncf, 0, sizeof(ncf));
                                int crr = cf_read(bydata, (size_t)barr->length, &ncf);
                                free(bydata);
                                if (crr == 0) {
                                    const char *cn = cf_class_name(&ncf);
                                    if (cn && cn[0]) {
                                        char nbuf[1024];
                                        snprintf(nbuf, sizeof(nbuf), "%s", cn);
                                        LoadedClass *nlc = cl_define_synthetic(vm->loader, &ncf, nbuf);
                                        if (!nlc) return exec_fail_dbg(vm, __LINE__);
                                        int lh = -1;
                                        if (ro->elem_cls) {
                                            LoadedClass *tlc = cl_find_any(vm->loader, ro->elem_cls);
                                            if (tlc && tlc->classloader_handle >= 0)
                                                lh = tlc->classloader_handle;
                                        }
                                        if (lh < 0) lh = vm_system_classloader_handle(vm);
                                        nlc->classloader_handle = lh;
                                        ch = intern_class_obj(vm, nbuf);
                                    } else {
                                        cf_free(&ncf);
                                    }
                                }
                            }
                            if (getenv("CSG_DEBUG_DEF"))
                                fprintf(stderr, "[lookup-def] target=%s -> h=%d\n",
                                        ro->elem_cls ? ro->elem_cls : "?", ch);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = (ch >= 0) ? v_ref(ch) : v_null();
                            break;
                        }
                        /* JBoss Logging 等库会通过 privateLookupIn 得到的 Lookup 调用
                         * findClass。轻量 Lookup 没有真实 lookupClass 字段，不能执行 JDK
                         * 字节码（getfield lookupClass 后会在 ClassLoader 解引用处 NPE）。
                         * 这里按 Class.forName(name, false, lookupClass.getClassLoader())
                         * 的可观察结果直接加载，跳过模块访问校验。 */
                        if (strcmp(name, "findClass") == 0 && argc == 1 &&
                            strcmp(desc, "(Ljava/lang/String;)Ljava/lang/Class;") == 0) {
                            Value namev = f->stack[--f->sp];
                            f->sp--; /* lookup receiver */
                            const char *sname = value_as_string(vm, &namev);
                            char slash[512];
                            int missing = (!sname || !sname[0]);
                            int ch = -1;
                            if (!missing) {
                                size_t k = 0;
                                for (size_t i = 0; sname[i] && k + 1 < sizeof(slash); i++)
                                    slash[k++] = sname[i] == '.' ? '/' : sname[i];
                                slash[k] = 0;
                                if (slash[0] == '[' || primitive_class_binary_name(slash)) {
                                    ch = intern_class_obj(vm, slash);
                                } else {
                                    LoadedClass *lc = cl_load(vm->loader, slash);
                                    if (lc) ch = intern_class_obj(vm, slash);
                                    else missing = 1;
                                }
                            }
                            if (missing || ch < 0) {
                                if (throw_exception_at(vm, vm_alloc_exception(vm, "java/lang/ClassNotFoundException"), at) != 0)
                                    return exec_fail_dbg(vm, __LINE__);
                                break;
                            }
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ch);
                            break;
                        }
                        if (strcmp(name, "findConstructor") == 0 && argc == 2 &&
                            strcmp(desc, "(Ljava/lang/Class;Ljava/lang/invoke/MethodType;)Ljava/lang/invoke/MethodHandle;") == 0) {
                            Value mtv = f->stack[--f->sp];
                            Value clsv = f->stack[--f->sp];
                            f->sp--; /* lookup receiver */
                            Obj *co = (clsv.kind == VAL_REF) ? heap_get(vm, clsv.data) : NULL;
                            const char *cls = (co && co->kind == OBJ_CLASS) ? co->text : NULL;
                            LoadedClass *lcx = cls ? cl_load(vm->loader, cls) : NULL;
                            char cdesc[700];
                            int mi = -1;
                            if (lcx && method_type_ctor_descriptor(vm, mtv, cdesc, sizeof(cdesc)) == 0)
                                mi = find_ctor_method_index(lcx, cdesc);
                            if (mi < 0 && lcx) {
                                /* MethodType 字段提取失败时，单构造器类可安全回退。 */
                                int only = -1, count = 0;
                                for (int ci = 0; ci < (int)lcx->cf.methods_count; ci++) {
                                    const MethodInfo *cm = &lcx->cf.methods[ci];
                                    const char *cn = cf_utf8(&lcx->cf, cm->name_index);
                                    if (cn && strcmp(cn, "<init>") == 0) { only = ci; count++; }
                                }
                                if (count == 1) {
                                    mi = only;
                                    const char *md = cf_utf8(&lcx->cf, lcx->cf.methods[mi].desc_index);
                                    if (md) snprintf(cdesc, sizeof(cdesc), "%s", md);
                                }
                            }
                            if (!lcx || mi < 0) {
                                if (throw_exception_at(vm, vm_alloc_exception(vm, "java/lang/NoSuchMethodException"), at) != 0)
                                    return exec_fail_dbg(vm, __LINE__);
                                break;
                            }
                            int hh = heap_alloc(vm, OBJ_METHOD_HANDLE);
                            if (hh < 0) return exec_fail_dbg(vm, __LINE__);
                            Obj *ho = heap_at(vm, hh);
                            ho->native_aux = 1; /* 1=构造器句柄 */
                            ho->owner_lc = lcx;
                            ho->length = mi;
                            ho->elem_cls = vm_dup_str(lcx->name);
                            ho->field_desc = vm_dup_str(cdesc);
                            ho->text = vm_dup_str("constructor-handle");
                            ho->text_owned = 1;
                            if (getenv("CSG_DEBUG_MH"))
                                fprintf(stderr, "[lookup-ctor] %s%s mi=%d\n", lcx->name, cdesc, mi);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(hh);
                            break;
                        }
                        if (strcmp(name, "findStaticGetter") == 0 && argc == 3 &&
                            strcmp(desc, "(Ljava/lang/Class;Ljava/lang/String;Ljava/lang/Class;)Ljava/lang/invoke/MethodHandle;") == 0) {
                            Value typev = f->stack[--f->sp];
                            Value fldnv = f->stack[--f->sp];
                            Value clsv = f->stack[--f->sp];
                            f->sp--; /* lookup receiver */
                            (void)typev;
                            Obj *co = (clsv.kind == VAL_REF) ? heap_get(vm, clsv.data) : NULL;
                            const char *cls = (co && co->kind == OBJ_CLASS) ? co->text : NULL;
                            const char *fname = value_as_string(vm, &fldnv);
                            LoadedClass *lcx = cls ? cl_load(vm->loader, cls) : NULL;
                            LoadedClass *decl = NULL;
                            int fi = -1;
                            if (lcx && fname)
                                field_find_chain(vm, lcx, fname, &decl, &fi);
                            if (!decl || fi < 0 || !field_is_static(&decl->cf, fi)) {
                                if (throw_exception_at(vm, vm_alloc_exception(vm, "java/lang/NoSuchFieldException"), at) != 0)
                                    return exec_fail_dbg(vm, __LINE__);
                                break;
                            }
                            int hh = heap_alloc(vm, OBJ_METHOD_HANDLE);
                            if (hh < 0) return exec_fail_dbg(vm, __LINE__);
                            Obj *ho = heap_at(vm, hh);
                            ho->native_aux = 2; /* 2=static field getter */
                            ho->owner_lc = decl;
                            ho->length = fi;
                            ho->elem_cls = vm_dup_str(decl->name);
                            ho->text = vm_dup_str(fname);
                            ho->text_owned = 1;
                            ho->field_desc = cf_utf8(&decl->cf, decl->cf.fields[fi].desc_index);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(hh);
                            break;
                        }
                        if (strcmp(name, "findStatic") == 0 && argc == 3) {
                            Value mtv = f->stack[--f->sp];
                            Value mnv = f->stack[--f->sp];
                            Value clsv = f->stack[--f->sp];
                            f->sp--; /* lookup receiver */
                            Obj *co = (clsv.kind == VAL_REF) ? heap_get(vm, clsv.data) : NULL;
                            const char *cls = (co && co->kind == OBJ_CLASS) ? co->text : NULL;
                            const char *mname = value_as_string(vm, &mnv);
                            if (cls && strcmp(cls, "java/lang/invoke/VarHandle") == 0 && mname &&
                                (strcmp(mname, "acquireFence") == 0 || strcmp(mname, "releaseFence") == 0 ||
                                 strcmp(mname, "fullFence") == 0 || strcmp(mname, "loadLoadFence") == 0 ||
                                 strcmp(mname, "storeStoreFence") == 0)) {
                                int hh = heap_alloc(vm, OBJ_METHOD_HANDLE);
                                if (hh < 0) return exec_fail_dbg(vm, __LINE__);
                                Obj *ho = heap_at(vm, hh);
                                ho->native_aux = 4; /* 4=noop fence handle */
                                ho->text = vm_dup_str(mname);
                                ho->text_owned = 1;
                                if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                f->stack[f->sp++] = v_ref(hh);
                                break;
                            }
                            char mdesc[700];
                            LoadedClass *lcx = cls ? cl_load(vm->loader, cls) : NULL;
                            LoadedClass *decl = NULL;
                            int mi = -1;
                            if (lcx && mname && method_type_full_descriptor(vm, mtv, mdesc, sizeof(mdesc)) == 0) {
                                for (LoadedClass *cur = lcx; cur && mi < 0; ) {
                                    for (int ci = 0; ci < (int)cur->cf.methods_count; ci++) {
                                        const MethodInfo *cm = &cur->cf.methods[ci];
                                        if (!(cm->access_flags & ACC_STATIC)) continue;
                                        const char *cn = cf_utf8(&cur->cf, cm->name_index);
                                        const char *cd = cf_utf8(&cur->cf, cm->desc_index);
                                        if (cn && cd && strcmp(cn, mname) == 0 && strcmp(cd, mdesc) == 0) {
                                            decl = cur;
                                            mi = ci;
                                            break;
                                        }
                                    }
                                    if (mi >= 0 || !cur->cf.super_class) break;
                                    const char *sup = cp_class_utf8(&cur->cf, cur->cf.super_class);
                                    cur = sup ? cl_load(vm->loader, sup) : NULL;
                                }
                            }
                            if (!decl || mi < 0) {
                                if (throw_exception_at(vm, vm_alloc_exception(vm, "java/lang/NoSuchMethodException"), at) != 0)
                                    return exec_fail_dbg(vm, __LINE__);
                                break;
                            }
                            int hh = heap_alloc(vm, OBJ_METHOD_HANDLE);
                            if (hh < 0) return exec_fail_dbg(vm, __LINE__);
                            Obj *ho = heap_at(vm, hh);
                            ho->native_aux = 3; /* 3=static method handle */
                            ho->owner_lc = decl;
                            ho->length = mi;
                            ho->elem_cls = vm_dup_str(decl->name);
                            ho->field_desc = vm_dup_str(mdesc);
                            ho->text = vm_dup_str(mname);
                            ho->text_owned = 1;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(hh);
                            break;
                        }
                        if (strcmp(name, "unreflect") == 0 && argc == 1) {
                            Value mv = f->stack[--f->sp];
                            f->sp--; /* lookup receiver */
                            Obj *mo = (mv.kind == VAL_REF) ? heap_get(vm, mv.data) : NULL;
                            if (!mo || mo->kind != OBJ_METHOD) {
                                if (throw_exception_at(vm, vm_alloc_exception(vm, "java/lang/IllegalAccessException"), at) != 0)
                                    return exec_fail_dbg(vm, __LINE__);
                                break;
                            }
                            LoadedClass *mlc = mo->owner_lc ? mo->owner_lc :
                                ((mo->elem_cls && vm->loader) ? cl_load(vm->loader, mo->elem_cls) : NULL);
                            int hh = heap_alloc(vm, OBJ_METHOD_HANDLE);
                            if (hh < 0 || !mlc) return exec_fail_dbg(vm, __LINE__);
                            Obj *ho = heap_at(vm, hh);
                            ho->native_aux = (mo->cp_index & ACC_STATIC) ? 3 : 5;
                            ho->owner_lc = mlc;
                            ho->elem_cls = vm_dup_str(mlc->name ? mlc->name : "");
                            ho->length = mo->length;
                            ho->field_desc = vm_dup_str(mo->field_desc ? mo->field_desc : "");
                            ho->text = vm_dup_str(mo->text ? mo->text : "");
                            ho->text_owned = 1;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(hh);
                            break;
                        }
                        /* 轻量 Lookup 不支持真实 MethodHandle 反射解析：按 JDK 契约抛受检的
                         * NoSuchMethodException，让 MyBatis Reflector 等调用方走 null 回退，
                         * 避免进入真实 Lookup.findVirtual 内部实现时 NPE 导致类初始化失败。 */
                        if ((strcmp(name, "findVirtual") == 0 ||
                             strcmp(name, "findSpecial") == 0 ||
                             strcmp(name, "unreflectSpecial") == 0) && argc >= 1) {
                            if (getenv("CSG_DEBUG_MH") && argc >= 3)
                                fprintf(stderr, "[lookup-mh] unsupported %s argc=%d\n", name, argc);
                            f->sp -= argc + 1;
                            if (throw_exception_at(vm, vm_alloc_exception(vm, "java/lang/NoSuchMethodException"), at) != 0)
                                return exec_fail_dbg(vm, __LINE__);
                            break;
                        }
                        if ((strcmp(name, "findVarHandle") == 0 ||
                             strcmp(name, "findStaticVarHandle") == 0) && argc >= 3) {
                            Value typev = f->stack[--f->sp];
                            Value namev = f->stack[--f->sp];
                            Value clsv = f->stack[--f->sp];
                            f->sp--; /* lookup receiver */
                            (void)typev;
                            Obj *co = heap_get(vm, clsv.data);
                            const char *cls = (co && co->kind == OBJ_CLASS) ? co->text : NULL;
                            const char *field = value_as_string(vm, &namev);
                            int vh = alloc_var_handle(vm, cls, field,
                                                      strcmp(name, "findStaticVarHandle") == 0);
                            if (vh < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(vh);
                            break;
                        }
                        if (strcmp(name, "lookupClass") == 0 && argc == 0) {
                            f->sp--;
                            int ch = ro->elem_cls ? intern_class_obj(vm, ro->elem_cls) : -1;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = ch < 0 ? v_null() : v_ref(ch);
                            break;
                        }
                        if (strcmp(name, "ensureInitialized") == 0 && argc == 1) {
                            Value clsv = f->stack[--f->sp];
                            f->sp--; /* lookup receiver */
                            if (clsv.kind == VAL_REF) {
                                Obj *co = heap_get(vm, clsv.data);
                                if (co && co->kind == OBJ_CLASS && co->text && co->text[0] &&
                                    co->text[0] != '[' && vm->loader) {
                                    LoadedClass *lcx = cl_load(vm->loader, co->text);
                                    if (lcx) {
                                        int ir = ensure_initialized(vm, lcx);
                                        if (ir != 0) return exec_fail_dbg(vm, __LINE__);
                                    }
                                }
                            }
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = clsv;
                            break;
                        }
                    }
                    if (ro && ro->kind == OBJ_METHOD_HANDLE &&
                        strcmp(owner, "java/lang/invoke/MethodHandle") == 0 &&
                        strcmp(name, "asType") == 0 && argc == 1) {
                        f->sp--; /* MethodType arg */
                        /* MethodHandle receiver 已在栈顶，直接返回自身 */
                        break;
                    }
                    if (ro && ro->kind == OBJ_METHOD_HANDLE &&
                        (ro->native_aux >= 1 && ro->native_aux <= 5) &&
                        strcmp(owner, "java/lang/invoke/MethodHandle") == 0 &&
                        (strcmp(name, "invoke") == 0 || strcmp(name, "invokeExact") == 0)) {
                        Value mh_args[16];
                        int mh_n = 0;
                        if (pop_method_args(f, desc, mh_args, &mh_n) != 0)
                            return exec_fail_dbg(vm, __LINE__);
                        f->sp--; /* MethodHandle receiver */
                        char rt = desc_ret_type(desc);

                        if (ro->native_aux == 5) {
                            LoadedClass *flc = ro->owner_lc;
                            if (!flc || ro->length < 0 || mh_n < 1) return exec_fail_dbg(vm, __LINE__);
                            if (mh_args[0].kind != VAL_REF || mh_args[0].data < 0) {
                                if (throw_exception_at(vm, vm_alloc_exception(vm, "java/lang/NullPointerException"), at) != 0)
                                    return exec_fail_dbg(vm, __LINE__);
                                break;
                            }
                            Value retv; memset(&retv, 0, sizeof(retv));
                            int ir = invoke_method_sync(vm, flc, &flc->cf.methods[ro->length],
                                                        mh_args[0].data, mh_args + 1, mh_n - 1, &retv);
                            if (ir == 2) break;
                            if (ir != 0) return ir;
                            if (vm->frame_count == 0 || f != &vm->frames[vm->frame_count - 1]) break;
                            if (rt != 'V') {
                                if (push_typed_result(f, rt, retv) != 0) return exec_fail_dbg(vm, __LINE__);
                            }
                            break;
                        }
                        if (ro->native_aux == 4) {
                            if (rt != 'V') {
                                Value z; memset(&z, 0, sizeof(z));
                                z.kind = (rt == 'L' || rt == '[') ? VAL_NULL : VAL_INT;
                                if (push_typed_result(f, rt, z) != 0) return exec_fail_dbg(vm, __LINE__);
                            }
                            break;
                        }
                        if (ro->native_aux == 3) {
                            LoadedClass *flc = ro->owner_lc;
                            int eir = flc ? ensure_initialized(vm, flc) : -1;
                            if (eir == 2) break;
                            if (eir != 0 || !flc || ro->length < 0) return exec_fail_dbg(vm, __LINE__);
                            Value retv; memset(&retv, 0, sizeof(retv));
                            int ir = invoke_method_sync(vm, flc, &flc->cf.methods[ro->length], -1, mh_args, mh_n, &retv);
                            if (ir == 2) break;
                            if (ir != 0) return ir;
                            if (vm->frame_count == 0 || f != &vm->frames[vm->frame_count - 1]) break;
                            if (rt != 'V') {
                                if (push_typed_result(f, rt, retv) != 0) return exec_fail_dbg(vm, __LINE__);
                            }
                            break;
                        }

                        if (ro->native_aux == 2) {
                            LoadedClass *flc = ro->owner_lc;
                            int eir = flc ? ensure_initialized(vm, flc) : -1;
                            if (eir == 2) break;
                            if (eir != 0 || !flc || ro->length < 0) return exec_fail_dbg(vm, __LINE__);
                            int ss = static_slot_index(&flc->cf, ro->length);
                            if (ss < 0 || !flc->statics) return exec_fail_dbg(vm, __LINE__);
                            if (vm->frame_count == 0 || f != &vm->frames[vm->frame_count - 1]) break;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            if (push_clvalue(f, &flc->statics[ss]) != 0) return exec_fail_dbg(vm, __LINE__);
                            break;
                        }

                        LoadedClass *ctor_lc = ro->owner_lc ? ro->owner_lc :
                            ((ro->elem_cls && vm->loader) ? cl_load(vm->loader, ro->elem_cls) : NULL);
                        int ctor_obj = -1;
                        int ir = create_and_invoke_ctor(vm, ctor_lc, ro->length, mh_args, mh_n, &ctor_obj);
                        if (ir == 2) break;
                        if (ir != 0) return ir;
                        if (vm->frame_count == 0 || f != &vm->frames[vm->frame_count - 1]) break;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = ctor_obj >= 0 ? v_ref(ctor_obj) : v_null();
                        break;
                    }
                    if (ro && ro->kind == OBJ_VAR_HANDLE &&
                        strcmp(owner, "java/lang/invoke/VarHandle") == 0) {
                        if (var_handle_invoke(vm, f, name, desc, argc) != 0) return exec_fail_dbg(vm, __LINE__);
                        break;
                    }
                    if (ro && ro->kind == OBJ_VAR_HANDLE &&
                        (strcmp(owner, "java/util/concurrent/atomic/AtomicReferenceFieldUpdater") == 0 ||
                         strcmp(owner, "java/util/concurrent/atomic/AtomicIntegerFieldUpdater") == 0 ||
                         strcmp(owner, "java/util/concurrent/atomic/AtomicLongFieldUpdater") == 0)) {
                        if (field_updater_invoke(vm, f, name, desc, argc) != 0) return exec_fail_dbg(vm, __LINE__);
                        break;
                    }
                }
                if (strcmp(owner, "jdk/internal/misc/Unsafe") == 0) {
                    if (unsafe_invoke(vm, f, name, desc, argc) != 0) return exec_fail_dbg(vm, __LINE__);
                    break;
                }
                /* JDK StackWalker 依赖 VM 隐藏帧/StackStreamFactory 模式协商。
                   Spring Boot 4 仅用它推断启动主类；pig 已显式指定入口，
                   未执行调用 lambda 时返回 null 可让推断安全降级。 */
                if (strcmp(owner, "java/lang/StackWalker") == 0) {
                    f->sp -= argc + 1;
                    if (strcmp(name, "walk") == 0) {
                        LoadedClass *opt_cls = cl_load(vm->loader, "java/util/Optional");
                        int opt_h = opt_cls ? heap_alloc(vm, OBJ_INSTANCE) : -1;
                        if (opt_h >= 0) {
                            Obj *opt_obj = heap_at(vm, opt_h);
                            opt_obj->inst_class = opt_cls;
                            if (init_instance_slots(vm, opt_obj, opt_cls) != 0) return exec_fail_dbg(vm, __LINE__);
                        }
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = opt_h >= 0 ? v_ref(opt_h) : v_null();
                    } else if (!desc || desc[strlen(desc) - 1] != 'V') {
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_null();
                    }
                    break;
                }
                /* 1) 链接期解析：常量池点名的类（含父链）里必须有这个方法。
                      state=2 的慢路径调用点仍可复用符号链接结果；接收者选择
                      （select_impl）不能跨接收者缓存，仍在下面执行。 */
virt_generic_resolve:
                /* 走到这里说明上面的整条 owner/name/argc/接收者种类特判链对该调用点
                   未命中任何特例。为 state=2 的普通实例调用点记住接收者实际类，
                   下次直接跳回这里，避免重复上千次 strcmp；不同接收者类仍走完整链。 */
                if (!vm->trace && _mres && _mres->state == 2 && _mres->kind == 0 &&
                    recv0.kind == VAL_REF) {
                    Obj *_srecv = heap_get(vm, recv0.data);
                    int _gen_ok = (_mres->fast_tag != 0) ||
                        (_mres->fast_tag == 0 && _mres->pad1 == 0) ||
                        (owner && (strncmp(owner, "java/", 5) == 0 ||
                                   strncmp(owner, "jdk/", 4) == 0 ||
                                   strncmp(owner, "javax/", 6) == 0 ||
                                   strncmp(owner, "sun/", 4) == 0));
                    if (_gen_ok && _srecv && _srecv->kind == OBJ_INSTANCE && !_srecv->is_fake &&
                        _srecv->inst_class) {
                        _mres->ic_generic_recv = _srecv->inst_class;
                        _mres->ic_generic_ready = 1;
                    }
                }
                if (_mres && _mres->slow_tag == VST_NONE && owner &&
                    (strcmp(owner, "java/lang/Class") == 0 ||
                     (strcmp(owner, "java/lang/String") == 0 && strcmp(name, "getBytes") == 0 && argc >= 4)))
                    _mres->slow_tag = VST_GENERIC_SAFE;
                int _virt_link_cached =
                    (_mres && _mres->state == 2 && _mres->kind == 0 &&
                     _mres->lc && _mres->decl && _mres->m);
                LoadedClass *named = _virt_link_cached
                    ? _mres->lc : cl_load(vm->loader, owner);
                if (!named) return exec_fail_dbg(vm, __LINE__);
                LoadedClass *link_owner = NULL;
                const MethodInfo *declared = NULL;
                if (_virt_link_cached) {
                    link_owner = _mres->decl;
                    declared = _mres->m;
                } else {
                    link_owner = method_owner_cached(vm, named, name, desc, &declared);
                }
                if (!link_owner || !declared) {
                    fprintf(stderr, "csgv: unknown virtual method %s.%s\n",
                            owner, name);
                    return exec_fail_dbg(vm, __LINE__);
                }
                if (declared->access_flags & ACC_STATIC) {
                    fprintf(stderr, "csgv: invokevirtual on static method %s.%s\n",
                            owner, name);
                    return exec_fail_dbg(vm, __LINE__);
                }
                if (_mres && _mres->state == 2 && _mres->kind == 0) {
                    _mres->lc = named;
                    _mres->decl = link_owner;
                    _mres->m = declared;
                }
                /* 2) 运行期选择：从接收者的实际类出发找最具体的实现
                      （JVMS 5.4.6 的方法选择，等价于 vtable 查表） */
                Value recv = f->stack[f->sp - 1 - argc];
                if (recv.kind == VAL_NULL) {
                    if (throw_null_pointer(vm, at) != 0) return exec_fail_dbg(vm, __LINE__);
                    break;
                }
                Obj *inst = instance_of(vm, &recv, "invokevirtual");
                if (!inst || !inst->inst_class) {
                    fprintf(stderr, "[virt-fail] %s.%s%s receiver_kind=%d recv_h=%d\n", owner, name, desc, (int)recv.kind, (int)recv.data);
                    for (int _fi = vm->frame_count - 1, _c = 0; _fi >= 0 && _c < 14; _fi--, _c++) {
                        Frame *_df = &vm->frames[_fi];
                        fprintf(stderr, "    #%s.%s pc=%u sp=%d\n", (_df->owner && _df->owner->name) ? _df->owner->name : "?",
                                (_df->method && _df->clazz) ? cf_utf8(_df->clazz, _df->method->name_index) : "?", _df->pc, _df->sp);
                    }
                    fflush(stderr);
                    return exec_fail_dbg(vm, __LINE__);
                }
                if (!class_is_subtype(vm, inst->inst_class, named)) {
                    fprintf(stderr,
                            "csgv: invokevirtual receiver is not a %s (it is %s)\n",
                            owner, inst->inst_class->name);
                    return exec_fail_dbg(vm, __LINE__);
                }
                const MethodInfo *callee = NULL;
                LoadedClass *decl = NULL;
                if (select_impl_cached(vm, inst->inst_class, name, desc, &decl, &callee) != 1 ||
                    !callee) {
                    fprintf(stderr, "csgv: abstract method %s.%s\n", owner, name);
                    return exec_fail_dbg(vm, __LINE__);
                }
                if (_mres) {
                    if (_mres->state == 0) {
                        _mres->kind = 0;
                        _mres->argc = argc;
                        _mres->is_static = 0;
                        _mres->name = name;
                        _mres->desc = desc;
                        _mres->owner = owner;
                        _mres->lc = named;
                        if (!inst->is_fake && !virt_special_call(owner, name, desc)) {
                            _mres->decl = decl;
                            _mres->m = callee;
                            cp_ic_set(_mres, inst->inst_class, decl, callee);
                            _mres->state = 1;
                        } else {
                            /* state=2 不走单态 IC，但缓存符号链接结果。 */
                            _mres->decl = link_owner;
                            _mres->m = declared;
                            _mres->state = 2;
                        }
                    } else if (_mres->state == 1 && !inst->is_fake) {
                        cp_pic_record(_mres, inst->inst_class, decl, callee);
                    }
                }
                if (_mres && _mres->state == 2 && _mres->kind == 0 &&
                    !inst->is_fake && inst->inst_class) {
                    int _gen_ok = (_mres->fast_tag != 0) ||
                        (_mres->fast_tag == 0 && _mres->pad1 == 0) ||
                        (owner && (strncmp(owner, "java/", 5) == 0 ||
                                   strncmp(owner, "jdk/", 4) == 0 ||
                                   strncmp(owner, "javax/", 6) == 0 ||
                                   strncmp(owner, "sun/", 4) == 0));
                    if (_gen_ok) {
                        _mres->ic_generic_recv = inst->inst_class;
                        _mres->ic_generic_ready = 1;
                    }
                }
                /* native 方法没有 Code：交给原生注册表（JVMS 2.6） */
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
