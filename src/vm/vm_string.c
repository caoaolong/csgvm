#include "vm_internal.h"

int ensure_initialized(Vm *vm, LoadedClass *lc);
int string_alloc(Vm *vm, const char *text, size_t len);
void csg_log_emit(Vm *vm, Frame *f, const char *logger_hint,
                         const char *level, const char *msg);

const char *string_text_slow(Vm *vm, Obj *o);
const char *value_as_string(Vm *vm, const Value *v) {
    if (v->kind == VAL_NULL) return "null";
    if (v->kind == VAL_REF) {
        Obj *o = heap_get(vm, v->data);
        if (o && string_is_object(o)) {
            if (o->text) return o->text;
            return string_text_slow(vm, o);
        }
    }
    { Obj *dbg = (v->kind == VAL_REF) ? heap_get(vm, v->data) : NULL;
      fprintf(stderr, "csgv: invalid reference value kind=%d data=%d objkind=%d ret=%p cls=%s\n",
              v->kind, v->data, dbg ? (int)dbg->kind : -1, __builtin_return_address(0),
              (dbg && dbg->inst_class && dbg->inst_class->name) ? dbg->inst_class->name : "-");
      if (vm && vm->frame_count > 0) {
          int dn = vm->frame_count < 12 ? vm->frame_count : 12;
          for (int di = vm->frame_count - 1; di >= vm->frame_count - dn; di--) {
              Frame *df = &vm->frames[di];
              const char *dcn = (df->owner && df->owner->name) ? df->owner->name : "?";
              const char *dmn = (df->method && df->clazz) ? cf_utf8(df->clazz, df->method->name_index) : "?";
              fprintf(stderr, "    #%s.%s pc=%u sp=%d\n", dcn, dmn ? dmn : "?", df->pc, df->sp);
          }
      } }
    return NULL;
}

uint32_t intern_str_hash(const char *s) {
    uint32_t h = 2166136261u;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        h ^= *p;
        h *= 16777619u;
    }
    return h;
}

int intern_tab_lookup_h(Vm *vm, int *tab, int cap, int cls_mode,
                             const char *text, uint32_t hv) {
    if (!tab || cap <= 0 || !text) return -1;
    uint32_t mask = (uint32_t)cap - 1;
    uint32_t pos = hv & mask;
    for (int probe = 0; probe < cap; probe++) {
        int h = tab[pos];
        if (h < 0) return -1;
        Obj *o = heap_get(vm, h);
        if (o && ((cls_mode && o->kind == OBJ_CLASS) ||
                  (!cls_mode && string_is_object(o))) &&
            o->text && (o->text == text || csg_streq(o->text, text)))
            return h;
        pos = (pos + 1) & mask;
    }
    return -1;
}

int intern_tab_lookup(Vm *vm, int *tab, int cap, int cls_mode,
                             const char *text) {
    return intern_tab_lookup_h(vm, tab, cap, cls_mode, text, intern_str_hash(text));
}

static int intern_tab_grow(Vm *vm, int **tab, int *cap) {
    int old_cap = *cap;
    int *old_tab = *tab;
    int new_cap = old_cap ? old_cap * 2 : 1024;
    int *nt = malloc((size_t)new_cap * sizeof(int));
    if (!nt) return -1;
    for (int i = 0; i < new_cap; i++) nt[i] = -1;
    if (old_tab) {
        for (int i = 0; i < old_cap; i++) {
            int h = old_tab[i];
            if (h < 0) continue;
            Obj *o = heap_get(vm, h);
            if (!o || !o->text) continue;
            uint32_t mask = (uint32_t)new_cap - 1;
            uint32_t pos = intern_str_hash(o->text) & mask;
            while (nt[pos] >= 0) pos = (pos + 1) & mask;
            nt[pos] = h;
        }
        free(old_tab);
    }
    *tab = nt;
    *cap = new_cap;
    return 0;
}

int intern_tab_insert_h(Vm *vm, int **tab, int *cap, int *count,
                             const char *text, int handle, int cls_mode,
                             uint32_t hv) {
    if (!*tab || *count * 2 >= *cap) {
        if (intern_tab_grow(vm, tab, cap) != 0) return -1;
    }
    uint32_t mask = (uint32_t)*cap - 1;
    uint32_t pos = hv & mask;
    while ((*tab)[pos] >= 0) {
        int h = (*tab)[pos];
        Obj *o = heap_get(vm, h);
        if (o && o->text && (o->text == text || csg_streq(o->text, text)) &&
            ((cls_mode && o->kind == OBJ_CLASS) ||
             (!cls_mode && string_is_object(o)))) {
            return h;
        }
        pos = (pos + 1) & mask;
    }
    (*tab)[pos] = handle;
    (*count)++;
    return handle;
}

int intern_tab_insert(Vm *vm, int **tab, int *cap, int *count,
                             const char *text, int handle, int cls_mode) {
    return intern_tab_insert_h(vm, tab, cap, count, text, handle, cls_mode,
                               intern_str_hash(text));
}

int intern_string(Vm *vm, ClassFile *cf, uint16_t cp_index) {
    if (!cf || cp_index == 0 || cp_index >= cf->cp_count) return -1;
    CpEntry *e = &cf->cp[cp_index];
    if (e->tag != 8) return -1;
    const char *text = cf_utf8(cf, e->u.class_ref.name_index);
    if (!text) return -1;
    /* 按文本全局去重，避免多类常量池下标碰撞；ldc 字符串具有驻留身份。 */
    uint32_t hv = intern_str_hash(text);
    int found = intern_tab_lookup_h(vm, vm->intern_str_tab, vm->intern_str_cap, 0, text, hv);
    if (found >= 0) return found;
    int h = string_alloc(vm, text, strlen(text));
    if (h < 0) return -1;
    return intern_tab_insert_h(vm, &vm->intern_str_tab, &vm->intern_str_cap,
                               &vm->intern_str_n, text, h, 0, hv);
}
/* 按 UTF-8 文本取驻留 String 句柄（不存在则创建并登记）。
   反射 getName / Class.getName 等高频路径用它避免每次调用都新分配字符串对象。 */
int intern_string_text(Vm *vm, const char *text) {
    if (!vm) return -1;
    if (!text) text = "";
    uint32_t hv = intern_str_hash(text);
    if (vm->intern_str_tab && vm->intern_str_cap > 0) {
        int found = intern_tab_lookup_h(vm, vm->intern_str_tab, vm->intern_str_cap,
                                        0, text, hv);
        if (found >= 0) return found;
    }
    int h = string_alloc(vm, text, strlen(text));
    if (h < 0) return -1;
    return intern_tab_insert_h(vm, &vm->intern_str_tab, &vm->intern_str_cap,
                               &vm->intern_str_n, text, h, 0, hv);
}
int heap_new_string(Vm *vm, const char *text, size_t len) {
    return string_alloc(vm, text, len);
}

/* 为紧凑 OBJ_STRING 预计算 CSIT 常用字段：length=UTF-16 长度（Java String.length），
   native_aux=coder(0=LATIN1/1=UTF16)，text_owned 高位标记纯 ASCII。
   使机器码快路径无需回 C 即可处理 length/isEmpty/coder/charAt/equals/startsWith。 */
static void string_compact_meta(Obj *so, const char *text, size_t len) {
    if (!so) return;
    int ascii = 1;
    size_t i = 0;
    while (i + 8 <= len) {
        uint64_t w;
        memcpy(&w, text + i, 8);
        if (w & 0x8080808080808080ULL) { ascii = 0; break; }
        i += 8;
    }
    if (ascii) {
        for (; i < len; i++)
            if ((unsigned char)text[i] >= 0x80u) { ascii = 0; break; }
    }
    if (ascii) {
        so->length = (int32_t)len;
        so->native_aux = 0;
        so->text_owned |= OBJ_FLAG_STR_ASCII;
        return;
    }
    int32_t units = 0;
    int coder = 0;
    const unsigned char *p = (const unsigned char *)text;
    const unsigned char *end = p + len;
    while (p < end) {
        uint32_t cp = *p++;
        if (cp < 0x80u) {
            units++;
        } else if ((cp & 0xE0u) == 0xC0u && p < end) {
            cp = ((cp & 0x1Fu) << 6) | (*p++ & 0x3Fu);
            units++;
            if (cp > 0xFFu) coder = 1;
        } else if ((cp & 0xF0u) == 0xE0u && p + 1 < end) {
            cp = ((cp & 0x0Fu) << 12) | ((uint32_t)(p[0] & 0x3Fu) << 6) | (p[1] & 0x3Fu);
            p += 2;
            units++;
            if (cp > 0xFFu) coder = 1;
        } else if ((cp & 0xF8u) == 0xF0u && p + 2 < end) {
            cp = ((cp & 0x07u) << 18) | ((uint32_t)(p[0] & 0x3Fu) << 12) |
                 ((uint32_t)(p[1] & 0x3Fu) << 6) | (p[2] & 0x3Fu);
            p += 3;
            units += 2;
            coder = 1;
        } else {
            units++;
            coder = 1;
        }
    }
    so->length = units;
    so->native_aux = coder;
}

/* 父类链占用的实例槽数：父类字段在前，子类追加（long 占 2） */
static char *string_units_to_utf8(const int32_t *units, int32_t count,
                                  size_t *out_len);

/* 缓存 java/lang/String 的实例字段槽布局（按 LoadedClass* 绑定，跨 VM 实例自动更新） */
static LoadedClass *g_str_layout_lc = NULL;
static int g_str_value_si = -1;
static int g_str_coder_si = -1;
static int g_str_hash_si = -1;
static int g_str_compact = 0;

static int string_ensure_layout(Vm *vm, LoadedClass *lc) {
    if (!lc) return -1;
    if (g_str_layout_lc == lc && g_str_value_si >= 0) return 0;
    LoadedClass *value_decl = NULL;
    int value_fi = -1;
    if (field_find_chain(vm, lc, "value", &value_decl, &value_fi) != 0) return -1;
    int value_si = instance_base(vm, value_decl) +
                   instance_slot_index(&value_decl->cf, value_fi);
    const char *vdesc = cf_utf8(&value_decl->cf,
                                value_decl->cf.fields[value_fi].desc_index);
    int compact = (vdesc && vdesc[0] == '[' && vdesc[1] == 'B') ? 1 : 0;
    int coder_si = -1;
    if (compact) {
        LoadedClass *coder_decl = NULL;
        int coder_fi = -1;
        if (field_find_chain(vm, lc, "coder", &coder_decl, &coder_fi) == 0) {
            coder_si = instance_base(vm, coder_decl) +
                       instance_slot_index(&coder_decl->cf, coder_fi);
        }
    }
    int hash_si = -1;
    {
        LoadedClass *hash_decl = NULL;
        int hash_fi = -1;
        if (field_find_chain(vm, lc, "hash", &hash_decl, &hash_fi) == 0) {
            hash_si = instance_base(vm, hash_decl) +
                      instance_slot_index(&hash_decl->cf, hash_fi);
        }
    }
    g_str_value_si = value_si;
    g_str_coder_si = coder_si;
    g_str_hash_si = hash_si;
    g_str_compact = compact;
    g_str_layout_lc = lc;
    return 0;
}

static LoadedClass *string_class(Vm *vm);

/* 导出 java/lang/String 实例字段槽位布局，供 CSIT 机器码快速读取真实 String 实例。 */
int string_layout_export(Vm *vm, int *value_si, int *coder_si, int *hash_si) {
    LoadedClass *lc = string_class(vm);
    if (!lc || string_ensure_layout(vm, lc) != 0) return -1;
    if (value_si) *value_si = g_str_value_si;
    if (coder_si) *coder_si = g_str_coder_si;
    if (hash_si) *hash_si = g_str_hash_si;
    return 0;
}

/* 延迟解码 JDK 字节码创建的 String 对象（它们没有 VM 的 UTF-8 文本缓存）。 */
const char *string_text_slow(Vm *vm, Obj *o) {
    if (!o || !o->inst_class || !o->slots) return "";
    if (string_ensure_layout(vm, o->inst_class) == 0) {
        int si = g_str_value_si;
        if (si < 0 || si >= o->slot_count) return "";
        ClValue *sv = &o->slots[si];
        if (sv->kind != VAL_REF) return "";
        Obj *arr = heap_get(vm, sv->data);
        if (!arr || !arr->ints) return "";
        if (!g_str_compact) {
            char *txt = string_units_to_utf8(arr->ints, arr->length, NULL);
            if (!txt) return "";
            o->text = txt;
            o->text_owned = 1;
            return o->text;
        }
        int coder = 0;
        if (g_str_coder_si >= 0 && g_str_coder_si < o->slot_count &&
            o->slots[g_str_coder_si].kind == VAL_INT)
            coder = o->slots[g_str_coder_si].data & 1;
        /* Latin1 纯 ASCII 快路径：无需分配中间 units 数组 */
        if (coder == 0) {
            int all_ascii = 1;
            for (int32_t i = 0; i < arr->length; i++) {
                if ((arr->ints[i] & 0xFF) >= 0x80) { all_ascii = 0; break; }
            }
            if (all_ascii) {
                char *txt = malloc((size_t)arr->length + 1);
                if (!txt) return "";
                for (int32_t i = 0; i < arr->length; i++) txt[i] = (char)(arr->ints[i] & 0x7F);
                txt[arr->length] = '\0';
                o->text = txt;
                o->text_owned = 1;
                return o->text;
            }
        }
        char *txt = NULL;
        int32_t s_units[256];
        if (coder == 0) {
            int32_t *units = (arr->length <= 256) ? s_units
                : malloc((size_t)(arr->length > 0 ? arr->length : 1) * sizeof(int32_t));
            if (!units) return "";
            for (int32_t i = 0; i < arr->length; i++) units[i] = arr->ints[i] & 0xFF;
            txt = string_units_to_utf8(units, arr->length, NULL);
            if (units != s_units) free(units);
        } else {
            int32_t count = arr->length / 2;
            int32_t *units = (count <= 256) ? s_units
                : malloc((size_t)(count > 0 ? count : 1) * sizeof(int32_t));
            if (!units) return "";
            for (int32_t i = 0; i < count; i++)
                units[i] = (arr->ints[i * 2] & 0xFF) | ((arr->ints[i * 2 + 1] & 0xFF) << 8);
            txt = string_units_to_utf8(units, count, NULL);
            if (units != s_units) free(units);
        }
        if (!txt) return "";
        o->text = txt;
        o->text_owned = 1;
        return o->text;
    }
    LoadedClass *decl = NULL;
    int fi = -1;
    if (field_find_chain(vm, o->inst_class, "value", &decl, &fi) != 0)
        return "";
    int si = instance_base(vm, decl) + instance_slot_index(&decl->cf, fi);
    if (si < 0 || si >= o->slot_count) return "";
    const char *vdesc = cf_utf8(&decl->cf, decl->cf.fields[fi].desc_index);
    if (!vdesc) return "";
    if (vdesc[0] == '[' && vdesc[1] == 'C') {
        ClValue *sv = &o->slots[si];
        if (sv->kind != VAL_REF) return "";
        Obj *arr = heap_get(vm, sv->data);
        if (!arr || !arr->ints) return "";
        char *txt = string_units_to_utf8(arr->ints, arr->length, NULL);
        if (!txt) return "";
        o->text = txt;
        o->text_owned = 1;
        return o->text;
    }
    if (vdesc[0] == '[' && vdesc[1] == 'B') {
        ClValue *sv = &o->slots[si];
        if (sv->kind != VAL_REF) return "";
        Obj *arr = heap_get(vm, sv->data);
        if (!arr || !arr->ints) return "";
        int coder = 0;
        LoadedClass *cd = NULL; int cfidx = -1;
        if (field_find_chain(vm, o->inst_class, "coder", &cd, &cfidx) == 0) {
            int csi = instance_base(vm, cd) + instance_slot_index(&cd->cf, cfidx);
            if (csi >= 0 && csi < o->slot_count && o->slots[csi].kind == VAL_INT)
                coder = o->slots[csi].data & 1;
        }
        char *txt = NULL;
        if (coder == 0) {
            int32_t *units = malloc((size_t)(arr->length > 0 ? arr->length : 1) * sizeof(int32_t));
            if (!units) return "";
            for (int32_t i = 0; i < arr->length; i++) units[i] = arr->ints[i] & 0xFF;
            txt = string_units_to_utf8(units, arr->length, NULL);
            free(units);
        } else {
            int32_t count = arr->length / 2;
            int32_t *units = malloc((size_t)(count > 0 ? count : 1) * sizeof(int32_t));
            if (!units) return "";
            for (int32_t i = 0; i < count; i++)
                units[i] = (arr->ints[i * 2] & 0xFF) | ((arr->ints[i * 2 + 1] & 0xFF) << 8);
            txt = string_units_to_utf8(units, count, NULL);
            free(units);
        }
        if (!txt) return "";
        o->text = txt;
        o->text_owned = 1;
        return o->text;
    }
    return "";
}
/* ---------- java/lang/String 真实对象 ---------- */

static LoadedClass *string_class(Vm *vm) {
    if (!vm || !vm->loader) return NULL;
    /* 同一加载器内 java/lang/String 的绑定不会变：按加载器缓存一次校验结果，
       省掉每次字符串分配都按名查一遍加载器链 */
    static ClassLoader *s_checked_loader = NULL;
    static LoadedClass *s_checked_lc = NULL;
    if (g_str_layout_lc && g_str_layout_lc == s_checked_lc && vm->loader == s_checked_loader &&
        g_str_layout_lc->init_state == CL_INIT_DONE)
        return g_str_layout_lc;
    if (g_str_layout_lc && g_str_layout_lc->init_state == CL_INIT_DONE &&
        cl_find_any(vm->loader, "java/lang/String") == g_str_layout_lc) {
        s_checked_loader = vm->loader;
        s_checked_lc = g_str_layout_lc;
        return g_str_layout_lc;
    }
    LoadedClass *lc = cl_load(vm->loader, "java/lang/String");
    if (!lc) return NULL;
    if (ensure_initialized(vm, lc) != 0) return NULL;
    (void)string_ensure_layout(vm, lc);
    return lc;
}

/* 把 UTF-8（含 class 文件 modified UTF-8 的常见编码）解码为 UTF-16 code units。
   调用方保证 out 至少有 len 个 int32_t 槽：4 字节补充字符展开成代理对后仍不超过
   原始字节数。 */
static int utf8_decode_to_units(const uint8_t *p, size_t len,
                               int32_t *out, int32_t *out_count) {
    size_t i = 0;
    int32_t n = 0;
    while (i < len) {
        uint32_t cp = 0;
        size_t extra = 0;
        uint8_t b = p[i];
        if (b < 0x80) {
            cp = b;
        } else if ((b & 0xE0) == 0xC0) {
            extra = 1;
            cp = b & 0x1F;
        } else if ((b & 0xF0) == 0xE0) {
            extra = 2;
            cp = b & 0x0F;
        } else if ((b & 0xF8) == 0xF0) {
            extra = 3;
            cp = b & 0x07;
        } else {
            return -1;
        }
        if (i + extra >= len) return -1;
        for (size_t k = 1; k <= extra; k++) {
            if ((p[i + k] & 0xC0) != 0x80) return -1;
            cp = (cp << 6) | (p[i + k] & 0x3F);
        }
        i += extra + 1;

        if (cp <= 0xFFFF) {
            out[n++] = (int32_t)cp;
        } else if (cp <= 0x10FFFF) {
            cp -= 0x10000;
            out[n++] = (int32_t)(0xD800 + (cp >> 10));
            out[n++] = (int32_t)(0xDC00 + (cp & 0x3FF));
        } else {
            return -1;
        }
    }
    if (out_count) *out_count = n;
    return 0;
}

/* 把 UTF-16 code units 写入 String 的 value 字段：
   - JDK17 CompactString：byte[] value + byte coder（LATIN1=0，UTF16=1）
   - 教学 rt：char[] value（无 coder 字段） */
static int string_store_units(Vm *vm, Obj *so, LoadedClass *lc,
                              const int32_t *units, int32_t count) {
    if (string_ensure_layout(vm, lc) != 0) {
        fprintf(stderr, "csgv: java/lang/String.value field is missing\n");
        return -1;
    }
    int value_si = g_str_value_si;
    if (value_si < 0 || value_si >= so->slot_count) return -1;
    int compact = g_str_compact;
    if (compact) {
        int wide = 0;
        for (int32_t i = 0; i < count; i++) {
            if (((uint32_t)units[i] & 0xFFFFu) > 0xFFu) { wide = 1; break; }
        }
        int32_t nbytes = wide ? count * 2 : count;
        int ah = heap_alloc(vm, OBJ_BYTE_ARRAY);
        if (ah < 0) return -1;
        Obj *ao = &(*heap_at(vm, ah));
        ao->length = nbytes;
        ao->ints = (int32_t *)vm_arena_alloc(vm, (size_t)(nbytes > 0 ? nbytes : 1) * sizeof(int32_t));
        ao->text_owned |= OBJ_FLAG_DATA_ARENA;
        if (!ao->ints) {
            fprintf(stderr, "csgv: out of memory for String.value\n");
            return -1;
        }
        for (int32_t i = 0; i < count; i++) {
            uint32_t c = (uint32_t)units[i] & 0xFFFFu;
            if (wide) {
                ao->ints[i * 2] = (int32_t)(c & 0xFFu);
                ao->ints[i * 2 + 1] = (int32_t)((c >> 8) & 0xFFu);
            } else {
                ao->ints[i] = (int32_t)c;
            }
        }
        so->slots[value_si].kind = VAL_REF;
        so->slots[value_si].data = ah;
        if (g_str_coder_si >= 0 && g_str_coder_si < so->slot_count) {
            so->slots[g_str_coder_si].kind = VAL_INT;
            so->slots[g_str_coder_si].data = wide ? 1 : 0;
        }
        so->length = ah + 1;
        so->cp_index = wide ? 1 : 0;
        return 0;
    }

    int ah = heap_alloc(vm, OBJ_CHAR_ARRAY);
    if (ah < 0) return -1;
    Obj *ao = &(*heap_at(vm, ah));
    ao->length = count;
    ao->ints = (int32_t *)vm_arena_alloc(vm, (size_t)(count > 0 ? count : 1) * sizeof(int32_t));
    ao->text_owned |= OBJ_FLAG_DATA_ARENA;
    if (!ao->ints) {
        fprintf(stderr, "csgv: out of memory for String.value\n");
        return -1;
    }
    if (count > 0) memcpy(ao->ints, units, (size_t)count * sizeof(int32_t));
    so->slots[value_si].kind = VAL_REF;
    so->slots[value_si].data = ah;
    return 0;
}

/* 把紧凑字符串（OBJ_STRING）原地升级为完整 OBJ_INSTANCE（有 value/coder/hash 槽）。
   句柄保持不变，旧引用继续有效；升级后 string_is_real 成立。 */
int string_materialize_real(Vm *vm, int handle) {
    Obj *so = heap_get(vm, handle);
    if (!so || so->kind != OBJ_STRING) return 0;
    LoadedClass *lc = string_class(vm);
    if (!lc) return -1;
    if (string_ensure_layout(vm, lc) != 0) return -1;

    const char *saved_text = so->text ? so->text : "";
    uint8_t saved_owned = (uint8_t)(so->text_owned & (uint8_t)~OBJ_FLAG_STR_ASCII);
    int32_t saved_hash = (int32_t)so->native_fd; /* 紧凑串缓存的 hashCode */
    size_t tlen = strlen(saved_text);
    int32_t stack_units[256];
    int32_t *units = (tlen < 256) ? stack_units
                                  : (int32_t *)malloc((tlen + 1) * sizeof(int32_t));
    if (!units) return -1;
    int32_t uc = 0;
    if (utf8_decode_to_units((const uint8_t *)saved_text, tlen, units, &uc) != 0) {
        if (units != stack_units) free(units);
        return -1;
    }

    so->kind = OBJ_INSTANCE;
    so->inst_class = lc;
    if (init_instance_slots(vm, so, lc) != 0) {
        if (units != stack_units) free(units);
        return -1;
    }
    if (string_store_units(vm, so, lc, units, uc) != 0) {
        if (units != stack_units) free(units);
        return -1;
    }
    if (units != stack_units) free(units);
    so->text = saved_text;
    so->text_owned = saved_owned;
    so->native_fd = -1;
    so->native_aux = -1;
    if (saved_hash != 0 && g_str_hash_si >= 0 && g_str_hash_si < so->slot_count) {
        so->slots[g_str_hash_si].kind = VAL_INT;
        so->slots[g_str_hash_si].data = saved_hash;
    }
    return 0;
}

/* 创建一个 java/lang/String 实例：真实对象槽 + value/coder + VM UTF-8 缓存。 */
int string_alloc(Vm *vm, const char *text, size_t len) {
    if (!vm) return -1;
    if (!text) {
        text = "";
        len = 0;
    }

    LoadedClass *lc = string_class(vm);
    if (!lc) {
        fprintf(stderr, "csgv: cannot load java/lang/String\n");
        return -1;
    }

    /* JDK17 紧凑字符串：只分配一个 OBJ_STRING + UTF-8 文本缓存，不预建
       byte[] value/槽位；真正访问 String 字段的代码路径由
       string_materialize_real 原地升级为完整实例。rt 模式保留真实实例。 */
    if (g_str_compact) {
        int h = heap_alloc(vm, OBJ_STRING);
        if (h < 0) return -1;
        Obj *so = &(*heap_at(vm, h));
        char *copy = (char *)vm_arena_alloc(vm, len + 1);
        if (!copy) {
            fprintf(stderr, "csgv: out of memory for String text cache\n");
            return -1;
        }
        if (len > 0) memcpy(copy, text, len);
        copy[len] = '\0';
        so->text = copy;
        so->text_owned = OBJ_FLAG_DATA_ARENA;
        string_compact_meta(so, copy, len);
        return h;
    }

    int h = heap_alloc(vm, OBJ_INSTANCE);
    if (h < 0) return -1;
    Obj *so = &(*heap_at(vm, h));
    so->inst_class = lc;
    if (init_instance_slots(vm, so, lc) != 0) return -1;

    /* 纯 ASCII 字符串（99%+ 场景）：字级扫描后单遍直写 Latin1 byte[] */
    int all_ascii = 1;
    {
        size_t si = 0;
        while (si + 8 <= len) {
            uint64_t w;
            memcpy(&w, text + si, 8);
            if (w & 0x8080808080808080ULL) { all_ascii = 0; break; }
            si += 8;
        }
        if (all_ascii) {
            for (; si < len; si++)
                if ((uint8_t)text[si] >= 0x80u) { all_ascii = 0; break; }
        }
    }
    if (all_ascii && string_ensure_layout(vm, lc) == 0 && g_str_compact &&
        g_str_value_si >= 0 && g_str_value_si < so->slot_count) {
        int ah = heap_alloc(vm, OBJ_BYTE_ARRAY);
        if (ah < 0) return -1;
        so = heap_at(vm, h);
        Obj *ao = heap_at(vm, ah);
        ao->length = (int32_t)len;
        ao->ints = (int32_t *)vm_arena_alloc(vm, (len > 0 ? len : 1u) * sizeof(int32_t));
        ao->text_owned |= OBJ_FLAG_DATA_ARENA;
        if (!ao->ints) return -1;
        {
            int32_t *dst = ao->ints;
            size_t si = 0;
            for (; si + 4 <= len; si += 4) {
                dst[si] = (int32_t)(uint8_t)text[si];
                dst[si + 1] = (int32_t)(uint8_t)text[si + 1];
                dst[si + 2] = (int32_t)(uint8_t)text[si + 2];
                dst[si + 3] = (int32_t)(uint8_t)text[si + 3];
            }
            for (; si < len; si++) dst[si] = (int32_t)(uint8_t)text[si];
        }
        so->slots[g_str_value_si].kind = VAL_REF;
        so->slots[g_str_value_si].data = ah;
        if (g_str_coder_si >= 0 && g_str_coder_si < so->slot_count) {
            so->slots[g_str_coder_si].kind = VAL_INT;
            so->slots[g_str_coder_si].data = 0;
        }
        so->length = ah + 1;
        so->cp_index = 0;
    } else {
        int32_t stack_units[256];
        int32_t *tmp_units = (len < 256) ? stack_units
            : malloc((len + 1) * sizeof(int32_t));
        if (!tmp_units) {
            fprintf(stderr, "csgv: out of memory for String units\n");
            return -1;
        }
        int32_t units = 0;
        if (utf8_decode_to_units((const uint8_t *)text, len, tmp_units, &units) != 0) {
            if (tmp_units != stack_units) free(tmp_units);
            fprintf(stderr, "csgv: malformed UTF-8 in String constant\n");
            return -1;
        }
        int sr = string_store_units(vm, so, lc, tmp_units, units);
        if (tmp_units != stack_units) free(tmp_units);
        if (sr != 0) return -1;
        so = heap_at(vm, h);
    }

    char *copy = (char *)vm_arena_alloc(vm, len + 1);
    if (!copy) {
        fprintf(stderr, "csgv: out of memory for String text cache\n");
        return -1;
    }
    if (len > 0) memcpy(copy, text, len);
    copy[len] = '\0';
    so->text = copy;
    so->text_owned = OBJ_FLAG_DATA_ARENA;
    return h;
}

/* 把 UTF-16 code units 编码成 VM 文本缓存使用的 UTF-8。
   合法代理对组合成补充字符；孤立代理按 3 字节写入，以保留 substring
   切断代理对后 Java String 仍可容纳该 UTF-16 单元的语义。 */
static char *string_units_to_utf8(const int32_t *units, int32_t count,
                                  size_t *out_len) {
    if (count < 0 || (count > 0 && !units)) return NULL;

    size_t cap = (size_t)count * 3u + 1u;
    char *buf = malloc(cap);
    if (!buf) return NULL;

    size_t n = 0;
    for (int32_t i = 0; i < count;) {
        uint32_t cp = (uint32_t)units[i] & 0xFFFFu;
        i++;

        if (cp >= 0xD800u && cp <= 0xDBFFu && i < count) {
            uint32_t low = (uint32_t)units[i] & 0xFFFFu;
            if (low >= 0xDC00u && low <= 0xDFFFu) {
                cp = 0x10000u + ((cp - 0xD800u) << 10) + (low - 0xDC00u);
                i++;
            }
        }

        if (cp < 0x80u) {
            buf[n++] = (char)cp;
        } else if (cp < 0x800u) {
            buf[n++] = (char)(0xC0u | (cp >> 6));
            buf[n++] = (char)(0x80u | (cp & 0x3Fu));
        } else if (cp < 0x10000u) {
            buf[n++] = (char)(0xE0u | (cp >> 12));
            buf[n++] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
            buf[n++] = (char)(0x80u | (cp & 0x3Fu));
        } else {
            buf[n++] = (char)(0xF0u | (cp >> 18));
            buf[n++] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
            buf[n++] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
            buf[n++] = (char)(0x80u | (cp & 0x3Fu));
        }
    }

    buf[n] = '\0';
    if (out_len) *out_len = n;
    return buf;
}

/* 从 UTF-16 code units 分配真实 String（substring/concat 等派生结果）。 */
static int string_alloc_from_units(Vm *vm, const int32_t *units, int32_t count) {
    if (!vm || count < 0 || (count > 0 && !units)) return -1;
    if ((size_t)count > SIZE_MAX / sizeof(int32_t)) return -1;

    LoadedClass *lc = string_class(vm);
    if (!lc) {
        fprintf(stderr, "csgv: cannot load java/lang/String\n");
        return -1;
    }

    if (g_str_compact) {
        char *text = string_units_to_utf8(units, count, NULL);
        if (!text) {
            fprintf(stderr, "csgv: out of memory for String text cache\n");
            return -1;
        }
        int h = heap_alloc(vm, OBJ_STRING);
        if (h < 0) { free(text); return -1; }
        Obj *so = &(*heap_at(vm, h));
        so->text = text;
        so->text_owned = OBJ_FLAG_TEXT_MALLOC;
        string_compact_meta(so, text, strlen(text));
        return h;
    }

    int h = heap_alloc(vm, OBJ_INSTANCE);
    if (h < 0) return -1;
    Obj *so = &(*heap_at(vm, h));
    so->inst_class = lc;
    if (init_instance_slots(vm, so, lc) != 0) return -1;

    if (string_store_units(vm, so, lc, units, count) != 0) return -1;

    char *text = string_units_to_utf8(units, count, NULL);
    if (!text) {
        fprintf(stderr, "csgv: out of memory for String text cache\n");
        return -1;
    }
    so->text = text;
    so->text_owned = 1;
    return h;
}

/* PrintStream 的输出流：fd=2 走 stderr，其余（含取不到字段）走 stdout。
   这是 System.out / System.err 的唯一区别——两个字段各持一个 PrintStream。 */
static FILE *printstream_out(Vm *vm, Value recv) {
    if (recv.kind != VAL_REF) return stdout;
    Obj *o = heap_get(vm, recv.data);
    if (!o || o->kind != OBJ_INSTANCE || !o->inst_class) return stdout;
    LoadedClass *decl = NULL;
    int fi = -1;
    if (field_find_chain(vm, o->inst_class, "fd", &decl, &fi) != 0) return stdout;
    int si = instance_base(vm, decl) + instance_slot_index(&decl->cf, fi);
    if (!o->slots || si < 0 || si >= o->slot_count) return stdout;
    if (o->slots[si].kind != VAL_INT) return stdout;
    return (int32_t)o->slots[si].data == 2 ? stderr : stdout;
}

/* 一个实参的文本形态。教学简化照旧：实例对象打印它的类名（不是 toString），
   `null` 打 "null"，char 打单字符（不是数字）。 */
static int native_put_value(Vm *vm, FILE *out, Value v, char type) {
    switch (type) {
        case 'Z': {
            int32_t x;
            if (value_as_int(&v, &x)) return -1;
            fputs(x ? "true" : "false", out);
            return 0;
        }
        case 'C': {
            int32_t x;
            if (value_as_int(&v, &x)) return -1;
            fputc((char)x, out);
            return 0;
        }
        case 'B':
        case 'S':
        case 'I': {
            int32_t x;
            if (value_as_int(&v, &x)) return -1;
            fprintf(out, "%d", x);
            return 0;
        }
        case 'L':
        case '[': {
            if (v.kind == VAL_NULL) {
                fputs("null", out);
                return 0;
            }
            Obj *o = heap_get(vm, v.data);
            if (o && string_is_object(o)) {
                const char *s = o->text ? o->text : string_text_slow(vm, o);
                fputs(s ? s : "", out);
            } else if (o && (o->kind == OBJ_CLASS || o->kind == OBJ_METHOD_TYPE ||
                             o->kind == OBJ_METHOD_HANDLE)) {
                fputs(o->text ? o->text : "", out);
            } else if (o && o->kind == OBJ_INSTANCE && o->inst_class &&
                       o->inst_class->name) {
                fputs(o->inst_class->name, out);
            } else {
                fputs("object", out);
            }
            return 0;
        }
        default:
            return -1;
    }
}

/* java/io/PrintStream 的 print/println 族。描述符决定怎么取值与怎么排版，
   方法名决定要不要补换行——与 JDK 的语义一致，只是排版细节沿用本工程的既有约定。 */
int native_printstream(Vm *vm, Frame *f, LoadedClass *decl,
                              const MethodInfo *m, int argc, uint32_t call_pc) {
    (void)call_pc;
    const char *name = cf_utf8(&decl->cf, m->name_index);
    const char *desc = cf_utf8(&decl->cf, m->desc_index);
    if (!name || !desc || desc[0] != '(') return -1;
    if (strcmp(name, "flush") == 0) {
        if (f->sp < 1) return -1;
        Value recv = f->stack[--f->sp];
        fflush(printstream_out(vm, recv));
        return 0;
    }
    if (strcmp(name, "write") == 0) {
        if (strcmp(desc, "([BII)V") == 0 && f->sp >= 4) {
            int len = (int)f->stack[f->sp - 1].data;
            int off = (int)f->stack[f->sp - 2].data;
            Value av = f->stack[f->sp - 3];
            FILE *out = printstream_out(vm, f->stack[f->sp - 4]);
            f->sp -= 4;
            Obj *ao = (av.kind == VAL_REF) ? heap_get(vm, av.data) : NULL;
            if (!ao || ao->kind != OBJ_BYTE_ARRAY || !ao->ints) return 0;
            if (off < 0) off = 0;
            if (len < 0 || off + len > ao->length) len = ao->length - off;
            /* write([BII) 不强制 flush：PrintStream 的缓冲交给 stdio，仅在 println/flush 时刷出，
               避免日志一行多次 print/write 各触发一次 NtWriteFile。 */
            for (int bi = 0; bi < len; bi++) fputc(ao->ints[off + bi] & 0xff, out);
            if (len > 0 && ao->ints[off + len - 1] == '\n') fflush(out);
            return 0;
        }
        if (strcmp(desc, "(I)V") == 0 && f->sp >= 2) {
            int c = (int)f->stack[f->sp - 1].data;
            FILE *out = printstream_out(vm, f->stack[f->sp - 2]);
            f->sp -= 2;
            fputc(c & 0xff, out);
            if ((c & 0xff) == '\n') fflush(out);
            return 0;
        }
        return 0;
    }
    int nl = strncmp(name, "println", 7) == 0;
    int slots = desc_arg_slots(desc);
    if (slots != argc) return -1;
    if (f->sp < argc + 1) return -1;

    char type = (argc > 0) ? desc[1] : 0;
    Value recv = f->stack[f->sp - 1 - argc];
    FILE *out = printstream_out(vm, recv);

    if (argc > 0) {
        if (type == 'J') {
            int64_t lv;
            if (pop_long(f, &lv) != 0) return -1;
            fprintf(out, "%" PRId64, lv);
        } else if (type == 'D') {
            double dv;
            if (pop_double(f, &dv) != 0) return -1;
            char num[64];
            format_finite_float(num, sizeof(num), dv);
            fputs(num, out);
        } else if (type == 'F') {
            Value v = f->stack[--f->sp];
            float fv;
            if (value_as_float(&v, &fv)) return -1;
            char num[64];
            format_finite_float(num, sizeof(num), (double)fv);
            fputs(num, out);
        } else {
            Value v = f->stack[--f->sp];
            if (native_put_value(vm, out, v, type) != 0) return -1;
        }
    }
    if (nl) { fputc('\n', out); fflush(out); }
    f->sp--;   /* 接收者 */
    return 0;
}

/* java/lang/String 的第一组 native 方法。与 PrintStream 不同，这些方法有返回值：
   实现自行弹掉接收者/参数，并把一个结果压回调用者操作数栈。 */
static inline int string_raw_bytes(Vm *vm, Obj *so, Obj **out_arr, int *out_coder);
static int32_t string_hash_cached(Vm *vm, Obj *so, Obj *arr, int coder);
static int32_t string_hash_compact(Obj *so);
static Obj *string_value_array(Vm *vm, Obj *so) {
    if (!string_is_real(so)) return NULL;
    if (so->length > 0) {
        Obj *arr = heap_get(vm, so->length - 1);
        if (arr && (arr->kind == OBJ_CHAR_ARRAY || arr->kind == OBJ_BYTE_ARRAY) && arr->ints)
            return arr;
    }
    if (!so->slots) return NULL;
    if (g_str_layout_lc != so->inst_class) {
        if (string_ensure_layout(vm, so->inst_class) != 0) return NULL;
    }
    int si = g_str_value_si;
    if (si < 0 || si >= so->slot_count) return NULL;
    ClValue *v = &so->slots[si];
    if (v->kind != VAL_REF || v->data < 0) return NULL;
    Obj *arr = heap_get(vm, v->data);
    if (!arr || (arr->kind != OBJ_CHAR_ARRAY && arr->kind != OBJ_BYTE_ARRAY) ||
        !arr->ints) return NULL;
    return arr;
}

int native_string_length(Vm *vm, Frame *f, LoadedClass *decl,
                                const MethodInfo *m, int argc, uint32_t call_pc) {
    (void)decl;
    (void)m;
    (void)call_pc;
    if (argc != 0 || f->sp < 1) return -1;
    Value recv = f->stack[--f->sp];
    Obj *so = heap_get(vm, recv.data);
    Obj *value = string_value_array(vm, so);
    if (!value) return -1;
    if (f->sp >= f->stack_cap) return -1;
    f->stack[f->sp++] = v_int(value->length);
    return 0;
}

int native_string_intern(Vm *vm, Frame *f, LoadedClass *decl,
                                 const MethodInfo *m, int argc, uint32_t call_pc) {
    (void)decl; (void)m; (void)call_pc;
    if (argc != 0 || f->sp < 1) return -1;
    /* JVM 规范：相等内容的 intern() 返回同一个规范实例。
       早期实现直接返回 this，导致运行期拼接/解码出的字符串驻留身份失效，
       依赖引用同一性的框架快速路径与缓存持续 miss（Spring/ASM 大量调用）。
       复用常量池驻留哈希表按 UTF-8 文本全局去重。 */
    Value recv = f->stack[f->sp - 1];
    Obj *so = (recv.kind == VAL_REF && recv.data >= 0) ? heap_get(vm, recv.data) : NULL;
    if (so && string_is_object(so)) {
        const char *text = so->text ? so->text : string_text_slow(vm, so);
        if (text) {
            int h = intern_tab_insert(vm, &vm->intern_str_tab, &vm->intern_str_cap,
                                      &vm->intern_str_n, text, recv.data, 0);
            if (h >= 0) f->stack[f->sp - 1] = v_ref(h);
        }
    }
    return 0;
}

int native_string_hash_code(Vm *vm, Frame *f, LoadedClass *decl,
                                  const MethodInfo *m, int argc, uint32_t call_pc) {
    (void)decl;
    (void)m;
    (void)call_pc;
    if (argc != 0 || f->sp < 1) return -1;
    Value recv = f->stack[--f->sp];
    Obj *so = (recv.kind == VAL_REF) ? heap_get(vm, recv.data) : NULL;
    if (so && so->kind == OBJ_STRING) {
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_int(string_hash_compact(so));
        return 0;
    }
    Obj *value = string_value_array(vm, so);
    if (!value) return -1;

    /* JDK String.hashCode：h = 31*h + s[i]。用无符号运算避免有符号溢出 UB，
       最后按 Java int 的二进制值转回 int32_t。CompactString 的结果写回 Java
       hash 字段（与 JDK 一致）；教学 rt 无 hash 字段时退回逐次计算。 */
    Obj *raw = NULL;
    int coder = 0;
    if (string_raw_bytes(vm, so, &raw, &coder) && raw == value) {
        int32_t hv = string_hash_cached(vm, so, raw, coder);
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_int(hv);
        return 0;
    }
    uint32_t h = 0;
    const int32_t *p = value->ints;
    for (int32_t i = 0; i < value->length; i++) {
        h = 31u * h + (uint32_t)p[i];
    }
    if (f->sp >= f->stack_cap) return -1;
    f->stack[f->sp++] = v_int((int32_t)h);
    return 0;
}

int native_string_equals(Vm *vm, Frame *f, LoadedClass *decl,
                               const MethodInfo *m, int argc, uint32_t call_pc) {
    (void)decl;
    (void)m;
    (void)call_pc;
    if (argc != 1 || f->sp < 2) return -1;

    Value arg = f->stack[--f->sp];
    Value recv = f->stack[--f->sp];
    Obj *self = heap_get(vm, recv.data);
    Obj *other = (arg.kind == VAL_REF && arg.data >= 0) ? heap_get(vm, arg.data) : NULL;

    int equal = 0;
    if (arg.kind != VAL_NULL && other && string_is_object(other)) {
        if (recv.data == arg.data) {
            equal = 1;
        } else {
            Obj *a = string_value_array(vm, self);
            Obj *b = string_value_array(vm, other);
            if (a && b && a->length == b->length) {
                if (a->length == 0)
                    equal = 1;
                else if (a->kind == b->kind)
                    equal = memcmp(a->ints, b->ints,
                                   (size_t)a->length * sizeof(int32_t)) == 0;
                else {
                    equal = 1;
                    for (int32_t i = 0; i < a->length; i++) {
                        if (a->ints[i] != b->ints[i]) { equal = 0; break; }
                    }
                }
            }
        }
    }

    if (f->sp >= f->stack_cap) return -1;
    f->stack[f->sp++] = v_int(equal ? 1 : 0);
    return 0;
}

int native_string_get_bytes(Vm *vm, Frame *f, LoadedClass *decl,
                                   const MethodInfo *m, int argc, uint32_t call_pc) {
    (void)decl; (void)m; (void)call_pc;
    if (f->sp < argc + 1) return -1;
    for (int i = 0; i < argc; i++) f->sp--;
    Value recv = f->stack[--f->sp];
    Obj *so = heap_get(vm, recv.data);
    if (!so) return -1;
    const char *txt = string_text_of(so);
    if (!txt) txt = string_text_slow(vm, so);
    if (!txt) txt = "";
    size_t n = strlen(txt);
    int ah = heap_alloc(vm, OBJ_BYTE_ARRAY);
    if (ah < 0) return -1;
    Obj *ao = &(*heap_at(vm, ah));
    ao->length = (int32_t)n;
    ao->ints = (int32_t *)vm_arena_alloc(vm, (size_t)(n > 0 ? n : 1) * sizeof(int32_t));
    ao->text_owned |= OBJ_FLAG_DATA_ARENA;
    if (!ao->ints) return -1;
    for (size_t i = 0; i < n; i++) ao->ints[i] = (unsigned char)txt[i];
    if (getenv("CSG_DEBUG_NIO"))
        fprintf(stderr, "[nio-stage] String.getBytes argc=%d len=%zu text=%.*s\n", argc, n, (int)(n < 80 ? n : 80), txt);
    if (f->sp >= f->stack_cap) return -1;
    f->stack[f->sp++] = v_ref(ah);
    return 0;
}

int native_string_char_at(Vm *vm, Frame *f, LoadedClass *decl,
                                 const MethodInfo *m, int argc, uint32_t call_pc) {
    (void)decl;
    (void)m;
    if (argc != 1 || f->sp < 2) return -1;

    Value index_value = f->stack[--f->sp];
    Value recv = f->stack[--f->sp];
    int32_t index = 0;
    if (value_as_int(&index_value, &index) != 0) return -1;

    Obj *self = heap_get(vm, recv.data);
    Obj *value = string_value_array(vm, self);
    if (!value || !value->ints) return -1;
    if (index < 0 || index >= value->length) {
        return throw_exception_at(
            vm,
            vm_alloc_exception(vm, "java/lang/StringIndexOutOfBoundsException"),
            call_pc);
    }

    if (f->sp >= f->stack_cap) return -1;
    /* char 在 JVM 栈上以 int 存在；char[] 已保证每个单元在 0..65535。 */
    f->stack[f->sp++] = v_int(value->ints[index] & 0xFFFF);
    return 0;
}

int native_string_substring(Vm *vm, Frame *f, LoadedClass *decl,
                                   const MethodInfo *m, int argc,
                                   uint32_t call_pc) {
    (void)decl;
    (void)m;
    if (argc != 1 || f->sp < 2) return -1;

    Value begin_value = f->stack[--f->sp];
    Value recv = f->stack[--f->sp];
    int32_t begin = 0;
    if (value_as_int(&begin_value, &begin) != 0) return -1;

    Obj *self = heap_get(vm, recv.data);
    Obj *value = string_value_array(vm, self);
    if (!value || !value->ints) return -1;

    int32_t length = value->length;
    if (begin < 0 || begin > length) {
        return throw_exception_at(
            vm,
            vm_alloc_exception(vm, "java/lang/StringIndexOutOfBoundsException"),
            call_pc);
    }

    int result = string_alloc_from_units(vm, value->ints + begin, length - begin);
    if (result < 0) return -1;
    if (f->sp >= f->stack_cap) return -1;
    f->stack[f->sp++] = v_ref(result);
    return 0;
}

int native_string_substring_range(Vm *vm, Frame *f, LoadedClass *decl,
                                         const MethodInfo *m, int argc,
                                         uint32_t call_pc) {
    (void)decl;
    (void)m;
    if (argc != 2 || f->sp < 3) return -1;

    Value end_value = f->stack[--f->sp];
    Value begin_value = f->stack[--f->sp];
    Value recv = f->stack[--f->sp];
    int32_t begin = 0;
    int32_t end = 0;
    if (value_as_int(&begin_value, &begin) != 0 ||
        value_as_int(&end_value, &end) != 0) {
        return -1;
    }

    Obj *self = heap_get(vm, recv.data);
    Obj *value = string_value_array(vm, self);
    if (!value || !value->ints) return -1;

    int32_t length = value->length;
    if (begin < 0 || end > length || begin > end) {
        return throw_exception_at(
            vm,
            vm_alloc_exception(vm, "java/lang/StringIndexOutOfBoundsException"),
            call_pc);
    }

    int result = string_alloc_from_units(vm, value->ints + begin, end - begin);
    if (result < 0) return -1;
    if (f->sp >= f->stack_cap) return -1;
    f->stack[f->sp++] = v_ref(result);
    return 0;
}

static int32_t string_index_of_code_point(const Obj *value, int32_t ch,
                                          int32_t from_index) {
    int32_t length = value->length;
    if (from_index < 0) from_index = 0;
    if (from_index > length) from_index = length;

    int32_t key[2];
    int32_t key_length = 1;
    if (ch >= 0x10000) {
        if (ch > 0x10FFFF) return -1;
        uint32_t cp = (uint32_t)ch - 0x10000u;
        key[0] = 0xD800 + (int32_t)(cp >> 10);
        key[1] = 0xDC00 + (int32_t)(cp & 0x3FFu);
        key_length = 2;
    } else if (ch < 0) {
        return -1;
    } else {
        key[0] = ch;
    }

    for (int32_t i = from_index; i + key_length <= length; i++) {
        if (key_length == 1) {
            if (value->ints[i] == key[0]) return i;
            continue;
        }
        if (value->ints[i] == key[0] && value->ints[i + 1] == key[1]) return i;
    }
    return -1;
}

int native_string_index_of(Vm *vm, Frame *f, LoadedClass *decl,
                                  const MethodInfo *m, int argc,
                                  uint32_t call_pc) {
    (void)decl;
    (void)m;
    (void)call_pc;
    if (argc != 1 || f->sp < 2) return -1;

    Value ch_value = f->stack[--f->sp];
    Value recv = f->stack[--f->sp];
    int32_t ch = 0;
    if (value_as_int(&ch_value, &ch) != 0) return -1;

    Obj *self = heap_get(vm, recv.data);
    Obj *value = string_value_array(vm, self);
    if (!value) return -1;

    if (f->sp >= f->stack_cap) return -1;
    f->stack[f->sp++] = v_int(string_index_of_code_point(value, ch, 0));
    return 0;
}

int native_string_index_of_from(Vm *vm, Frame *f, LoadedClass *decl,
                                       const MethodInfo *m, int argc,
                                       uint32_t call_pc) {
    (void)decl;
    (void)m;
    (void)call_pc;
    if (argc != 2 || f->sp < 3) return -1;

    Value from_value = f->stack[--f->sp];
    Value ch_value = f->stack[--f->sp];
    Value recv = f->stack[--f->sp];
    int32_t ch = 0;
    int32_t from_index = 0;
    if (value_as_int(&ch_value, &ch) != 0 ||
        value_as_int(&from_value, &from_index) != 0) {
        return -1;
    }

    Obj *self = heap_get(vm, recv.data);
    Obj *value = string_value_array(vm, self);
    if (!value) return -1;

    if (f->sp >= f->stack_cap) return -1;
    f->stack[f->sp++] = v_int(
        string_index_of_code_point(value, ch, from_index));
    return 0;
}

int native_string_concat(Vm *vm, Frame *f, LoadedClass *decl,
                                const MethodInfo *m, int argc,
                                uint32_t call_pc) {
    (void)decl;
    (void)m;
    if (argc != 1 || f->sp < 2) return -1;

    Value arg = f->stack[--f->sp];
    Value recv = f->stack[--f->sp];

    if (arg.kind == VAL_NULL) {
        return throw_null_pointer(vm, call_pc);
    }

    Obj *self = heap_get(vm, recv.data);
    Obj *left = string_value_array(vm, self);
    Obj *other_obj = (arg.kind == VAL_REF && arg.data >= 0)
                         ? heap_get(vm, arg.data)
                         : NULL;
    Obj *right = string_value_array(vm, other_obj);
    if (!left || !right) return -1;

    /* JDK：参数为空串时直接返回 this。 */
    if (right->length == 0) {
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = recv;
        return 0;
    }

    int64_t total64 = (int64_t)left->length + (int64_t)right->length;
    if (left->length < 0 || right->length < 0 || total64 > INT32_MAX) return -1;
    int32_t total = (int32_t)total64;

    int32_t *joined = malloc((size_t)total * sizeof(int32_t));
    if (!joined) {
        fprintf(stderr, "csgv: out of memory for String.concat\n");
        return -1;
    }
    if (left->length > 0) {
        memcpy(joined, left->ints, (size_t)left->length * sizeof(int32_t));
    }
    if (right->length > 0) {
        memcpy(joined + left->length, right->ints,
               (size_t)right->length * sizeof(int32_t));
    }

    int result = string_alloc_from_units(vm, joined, total);
    free(joined);
    if (result < 0) return -1;

    if (f->sp >= f->stack_cap) return -1;
    f->stack[f->sp++] = v_ref(result);
    return 0;
}

/* String 高频查询方法的受控快速实现。
   返回 1=已处理并压入结果；0=形态不适合，回退原解释路径；-1=致命错误。
   只覆盖语义可直接用 UTF-8 文本/ASCII 下标表达的常见形态，复杂偏移与
   非 ASCII 下标仍交给 JDK 字节码，避免在这里实现完整 UTF-16 边界语义。 */
static int locale_is_standard_ascii(Vm *vm, Value loc) {
    if (loc.kind != VAL_REF) return 0; /* VAL_NULL 交给原方法抛 NPE */
    Obj *lo = heap_get(vm, loc.data);
    if (!lo || lo->kind != OBJ_INSTANCE || !lo->inst_class || !lo->slots) return 0;
    if (lo->is_fake) return 1;
    static LoadedClass *s_loc_lc = NULL, *s_bl_lc = NULL;
    static int s_bl_si = -1, s_lang_si = -1;
    if (s_loc_lc != lo->inst_class) {
        LoadedClass *d = NULL; int fi = -1;
        if (field_find_chain(vm, lo->inst_class, "baseLocale", &d, &fi) != 0) return 0;
        s_bl_si = instance_base(vm, d) + instance_slot_index(&d->cf, fi);
        s_loc_lc = lo->inst_class;
    }
    if (s_bl_si < 0 || s_bl_si >= lo->slot_count || lo->slots[s_bl_si].kind != VAL_REF) return 1;
    Obj *blo = heap_get(vm, lo->slots[s_bl_si].data);
    if (!blo || blo->kind != OBJ_INSTANCE || !blo->inst_class || !blo->slots) return 1;
    if (s_bl_lc != blo->inst_class) {
        LoadedClass *d = NULL; int fi = -1;
        if (field_find_chain(vm, blo->inst_class, "language", &d, &fi) != 0) return 1;
        s_lang_si = instance_base(vm, d) + instance_slot_index(&d->cf, fi);
        s_bl_lc = blo->inst_class;
    }
    if (s_lang_si < 0 || s_lang_si >= blo->slot_count || blo->slots[s_lang_si].kind != VAL_REF) return 1;
    Value lv = v_ref(blo->slots[s_lang_si].data);
    const char *lang = value_as_string(vm, &lv);
    if (!lang || !lang[0]) return 1;
    if (lang[0] == 't' && lang[1] == 'r' && lang[2] == 0) return 0;
    if (lang[0] == 'a' && lang[1] == 'z' && lang[2] == 0) return 0;
    if (lang[0] == 'l' && lang[1] == 't' && lang[2] == 0) return 0;
    return 1;
}

/* 提取 String 实例底层 byte[] value 与 coder（0=LATIN1, 1=UTF16），零分配无副作用。 */
static inline int string_raw_bytes(Vm *vm, Obj *so, Obj **out_arr, int *out_coder) {
    if (!so || so->kind != OBJ_INSTANCE || !so->inst_class ||
        !so->inst_class->is_string_class) return 0;
    if (g_str_compact && so->length > 0) {
        Obj *arr = heap_get(vm, so->length - 1);
        if (arr && arr->kind == OBJ_BYTE_ARRAY && (arr->length <= 0 || arr->ints)) {
            *out_arr = arr;
            *out_coder = so->cp_index ? 1 : 0;
            return 1;
        }
    }
    if (!so->slots) return 0;
    if (g_str_layout_lc != so->inst_class &&
        string_ensure_layout(vm, so->inst_class) != 0) return 0;
    if (!g_str_compact || g_str_value_si < 0 || g_str_value_si >= so->slot_count) return 0;
    if (so->slots[g_str_value_si].kind != VAL_REF) return 0;
    Obj *arr = heap_get(vm, so->slots[g_str_value_si].data);
    if (!arr || arr->kind != OBJ_BYTE_ARRAY || (arr->length > 0 && !arr->ints)) return 0;
    int coder = 0;
    if (g_str_coder_si >= 0 && g_str_coder_si < so->slot_count &&
        so->slots[g_str_coder_si].kind == VAL_INT) {
        coder = so->slots[g_str_coder_si].data;
    }
    so->length = so->slots[g_str_value_si].data + 1;
    so->cp_index = (uint16_t)(coder ? 1 : 0);
    *out_arr = arr;
    *out_coder = coder;
    return 1;
}

/* 紧凑字符串（OBJ_STRING，未物化为真实 String 实例）的 hashCode：
   结果缓存在 native_fd（0 表示未计算，与 JDK String.hash 语义一致），
   避免 ConcurrentHashMap/HashMap 查找时对同一文本反复扫描 UTF-8 字节。 */
static int32_t string_hash_compact(Obj *so) {
    int32_t cached = (int32_t)so->native_fd;
    if (cached != 0) return cached;
    const unsigned char *p = (const unsigned char *)(so->text ? so->text : "");
    uint32_t h = 0;
    while (*p) {
        uint32_t cp = *p++;
        if (cp < 0x80u) { h = 31u * h + cp; continue; }
        uint32_t v;
        int extra;
        if ((cp & 0xE0u) == 0xC0u) { v = cp & 0x1Fu; extra = 1; }
        else if ((cp & 0xF0u) == 0xE0u) { v = cp & 0x0Fu; extra = 2; }
        else if ((cp & 0xF8u) == 0xF0u) { v = cp & 0x07u; extra = 3; }
        else { h = 31u * h + cp; continue; }
        for (int i = 0; i < extra; i++) {
            if ((*p & 0xC0u) != 0x80u) break;
            v = (v << 6) | (*p++ & 0x3Fu);
        }
        if (v < 0x10000u) {
            h = 31u * h + v;
        } else {
            v -= 0x10000u;
            h = 31u * h + (0xD800u + (v >> 10));
            h = 31u * h + (0xDC00u + (v & 0x3FFu));
        }
    }
    int32_t rh = (int32_t)h;
    if (rh != 0) so->native_fd = rh;
    return rh;
}

/* String.hashCode 的缓存入口：把计算结果写回 JDK String.hash 字段，
   避免 HashMap/Spring 反复对同一长字符串（类名、路径、注解值）从头扫描。 */
static int32_t string_hash_cached(Vm *vm, Obj *so, Obj *arr, int coder) {
    (void)vm;
    if (g_str_hash_si >= 0 && g_str_hash_si < so->slot_count &&
        so->slots[g_str_hash_si].kind == VAL_INT &&
        so->slots[g_str_hash_si].data != 0) {
        return (int32_t)so->slots[g_str_hash_si].data;
    }
    uint32_t h = 0;
    const int32_t *p = arr->ints;
    int32_t n = arr->length;
    if (coder == 0) {
        for (int32_t i = 0; i < n; i++) h = 31u * h + (uint32_t)(p[i] & 0xFF);
    } else {
        for (int32_t i = 0; i + 1 < n; i += 2) {
            uint32_t u = (uint32_t)(p[i] & 0xFF) | ((uint32_t)(p[i + 1] & 0xFF) << 8);
            h = 31u * h + u;
        }
    }
    int32_t rh = (int32_t)h;
    if (rh != 0 && g_str_hash_si >= 0 && g_str_hash_si < so->slot_count) {
        so->slots[g_str_hash_si].kind = VAL_INT;
        so->slots[g_str_hash_si].data = rh;
    }
    return rh;
}

/* String 虚方法内建子操作编号 + owner 分类；惰性分类一次后存入 CpMethodRes.sv_tag，
   热路径按编号直接分支，不再每次对 owner/name/desc 做多轮 strcmp。 */
enum {
    SVO_NONE = 0, SVO_LENGTH = 1, SVO_ISEMPTY = 2, SVO_CODER = 3, SVO_ISLATIN1 = 4,
    SVO_HASHCODE = 5, SVO_CHARAT = 6, SVO_TOUPPER = 7, SVO_TOLOWER = 8,
    SVO_EQUALS = 9, SVO_ENDSWITH = 10, SVO_INDEXOFS = 11, SVO_STARTSWITH = 12,
    SVO_INDEXOFI = 13
};
/* sv_tag 哨兵 SV_TAG_DEAD（定义于 vm_internal.h）：owner 不属于 String 内建族 */

uint16_t string_virtual_classify(const char *owner, const char *name, const char *desc) {
    if (!owner || !name || !desc) return SV_TAG_DEAD;
    int ot = 0;
    if (strcmp(owner, "java/lang/String") == 0) ot = SV_OWNER_STRING;
    else if (strcmp(owner, "java/lang/Object") == 0) ot = SV_OWNER_OBJECT;
    else if (strcmp(owner, "java/lang/CharSequence") == 0) ot = SV_OWNER_CHARSEQ;
    else if (strcmp(owner, "java/lang/Comparable") == 0) ot = SV_OWNER_COMPARABLE;
    if (!ot) return SV_TAG_DEAD;
    int op = SVO_NONE;
    /* 与下方 string_virtual_builtin 的每个分支条件一一对应（按 name/desc 归类一次） */
    if (strcmp(name, "length") == 0 && strcmp(desc, "()I") == 0) op = SVO_LENGTH;
    else if (strcmp(name, "isEmpty") == 0 && strcmp(desc, "()Z") == 0) op = SVO_ISEMPTY;
    else if (ot == SV_OWNER_STRING && strcmp(name, "coder") == 0) op = SVO_CODER;
    else if (ot == SV_OWNER_STRING && strcmp(name, "isLatin1") == 0) op = SVO_ISLATIN1;
    else if (strcmp(name, "hashCode") == 0 && strcmp(desc, "()I") == 0) op = SVO_HASHCODE;
    else if (strcmp(name, "charAt") == 0 && strcmp(desc, "(I)C") == 0) op = SVO_CHARAT;
    else if (ot == SV_OWNER_STRING && strcmp(name, "toUpperCase") == 0 &&
             (strcmp(desc, "()Ljava/lang/String;") == 0 ||
              strcmp(desc, "(Ljava/util/Locale;)Ljava/lang/String;") == 0)) op = SVO_TOUPPER;
    else if (ot == SV_OWNER_STRING && strcmp(name, "toLowerCase") == 0 &&
             (strcmp(desc, "()Ljava/lang/String;") == 0 ||
              strcmp(desc, "(Ljava/util/Locale;)Ljava/lang/String;") == 0)) op = SVO_TOLOWER;
    else if (strcmp(name, "equals") == 0 && strcmp(desc, "(Ljava/lang/Object;)Z") == 0) op = SVO_EQUALS;
    else if (ot == SV_OWNER_STRING && strcmp(name, "endsWith") == 0 &&
             strcmp(desc, "(Ljava/lang/String;)Z") == 0) op = SVO_ENDSWITH;
    else if (ot == SV_OWNER_STRING && strcmp(name, "indexOf") == 0 &&
             (strcmp(desc, "(Ljava/lang/String;)I") == 0 ||
              strcmp(desc, "(Ljava/lang/String;I)I") == 0)) op = SVO_INDEXOFS;
    else if (ot == SV_OWNER_STRING && strcmp(name, "startsWith") == 0 &&
             (strcmp(desc, "(Ljava/lang/String;)Z") == 0 ||
              strcmp(desc, "(Ljava/lang/String;I)Z") == 0)) op = SVO_STARTSWITH;
    else if (ot == SV_OWNER_STRING && strcmp(name, "indexOf") == 0 &&
             (strcmp(desc, "(I)I") == 0 || strcmp(desc, "(II)I") == 0)) op = SVO_INDEXOFI;
    return (uint16_t)((ot << 8) | op);
}

int string_virtual_builtin(Vm *vm, Frame *f, const char *owner,
                                  const char *name, const char *desc,
                                  int argc, uint32_t call_pc, uint16_t sv_tag) {
    if (sv_tag == SV_TAG_DEAD) return 0;
    if (sv_tag == 0) {
        /* 无调用点缓存（解释器/无 mres 场景）：现场分类一次，仍是零 strcmp 分支 */
        sv_tag = string_virtual_classify(owner, name, desc);
        if (sv_tag == SV_TAG_DEAD) return 0;
    }
    uint8_t svop = (uint8_t)(sv_tag & 0xFF);
    int owner_is_str = ((sv_tag >> 8) == SV_OWNER_STRING);
#define SV_NAME_IS(code, lit) ((void)sizeof(lit), svop == (code))
/* 保持 strcmp 风格：相等返回 0 */
#define SV_DESC_IS(code, lit) ((void)sizeof(lit), (svop == (code)) ? 0 : 1)

    if (argc == 0 && SV_NAME_IS(SVO_LENGTH, "length") && SV_DESC_IS(SVO_LENGTH, "()I") == 0) {
        Value recv = f->stack[f->sp - 1];
        if (recv.kind == VAL_NULL) return owner_is_str ? (throw_null_pointer(vm, call_pc) == 0 ? 1 : -1) : 0;
        if (recv.kind != VAL_REF) return 0;
        Obj *so = heap_get(vm, recv.data);
        if (so && so->kind == OBJ_STRING && so->length >= 0) {
            f->stack[f->sp - 1] = v_int(so->length);
            return 1;
        }
        Obj *arr = NULL; int coder = 0;
        if (string_raw_bytes(vm, so, &arr, &coder)) {
            f->stack[f->sp - 1] = v_int(coder == 0 ? arr->length : (arr->length >> 1));
            return 1;
        }
        if (!string_is_object(so)) return 0;
        const char *s = value_as_string(vm, &recv);
        if (!s) return 0;
        size_t len = 0;
        while (s[len]) {
            if ((unsigned char)s[len] >= 0x80) return 0;
            len++;
        }
        f->stack[f->sp - 1] = v_int((int32_t)len);
        return 1;
    }

    if (argc == 0 && SV_NAME_IS(SVO_ISEMPTY, "isEmpty") && SV_DESC_IS(SVO_ISEMPTY, "()Z") == 0) {
        Value recv = f->stack[f->sp - 1];
        if (recv.kind == VAL_NULL) return owner_is_str ? (throw_null_pointer(vm, call_pc) == 0 ? 1 : -1) : 0;
        if (recv.kind != VAL_REF) return 0;
        Obj *so = heap_get(vm, recv.data);
        if (so && so->kind == OBJ_STRING && so->length >= 0) {
            f->stack[f->sp - 1] = v_int(so->length == 0 ? 1 : 0);
            return 1;
        }
        Obj *arr = NULL; int coder = 0;
        if (string_raw_bytes(vm, so, &arr, &coder)) {
            f->stack[f->sp - 1] = v_int(arr->length == 0 ? 1 : 0);
            return 1;
        }
        if (!string_is_object(so)) return 0;
        const char *s = value_as_string(vm, &recv);
        if (!s) return 0;
        f->stack[f->sp - 1] = v_int(s[0] == '\0' ? 1 : 0);
        return 1;
    }

    if (owner_is_str && argc == 0 &&
        (SV_NAME_IS(SVO_CODER, "coder") || SV_NAME_IS(SVO_ISLATIN1, "isLatin1"))) {
        Value recv = f->stack[f->sp - 1];
        if (recv.kind == VAL_NULL) return throw_null_pointer(vm, call_pc) == 0 ? 1 : -1;
        if (recv.kind != VAL_REF) return 0;
        Obj *so = heap_get(vm, recv.data);
        if (so && so->kind == OBJ_STRING) {
            int coder = so->native_aux;
            f->stack[f->sp - 1] = v_int(name[0] == 'c' ? coder : (coder == 0 ? 1 : 0));
            return 1;
        }
        Obj *arr = NULL; int coder = 0;
        if (string_raw_bytes(vm, so, &arr, &coder)) {
            f->stack[f->sp - 1] = v_int(name[0] == 'c' ? coder : (coder == 0 ? 1 : 0));
            return 1;
        }
        return 0;
    }

    if (argc == 0 && SV_NAME_IS(SVO_HASHCODE, "hashCode") && SV_DESC_IS(SVO_HASHCODE, "()I") == 0) {
        Value recv = f->stack[f->sp - 1];
        if (recv.kind == VAL_NULL) return owner_is_str ? (throw_null_pointer(vm, call_pc) == 0 ? 1 : -1) : 0;
        if (recv.kind != VAL_REF) return 0;
        Obj *so = heap_get(vm, recv.data);
        if (so && so->kind == OBJ_STRING) {
            f->stack[f->sp - 1] = v_int(string_hash_compact(so));
            return 1;
        }
        Obj *arr = NULL; int coder = 0;
        if (string_raw_bytes(vm, so, &arr, &coder)) {
            f->stack[f->sp - 1] = v_int(string_hash_cached(vm, so, arr, coder));
            return 1;
        }
        if (!string_is_object(so)) return 0;
        const char *s = value_as_string(vm, &recv);
        if (!s) return 0;
        uint32_t h = 0;
        for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
            if (*p >= 0x80) return 0;
            h = 31u * h + (uint32_t)(*p);
        }
        f->stack[f->sp - 1] = v_int((int32_t)h);
        return 1;
    }

    if (argc == 1 && SV_NAME_IS(SVO_CHARAT, "charAt") && SV_DESC_IS(SVO_CHARAT, "(I)C") == 0) {
        Value idxv = f->stack[f->sp - 1];
        Value recv = f->stack[f->sp - 2];
        if (recv.kind == VAL_NULL) return owner_is_str ? (throw_null_pointer(vm, call_pc) == 0 ? 1 : -1) : 0;
        if (recv.kind != VAL_REF) return 0;
        int32_t idx = 0;
        if (value_as_int(&idxv, &idx) != 0 || idx < 0) return 0;
        Obj *so = heap_get(vm, recv.data);
        if (so && so->kind == OBJ_STRING && (so->text_owned & OBJ_FLAG_STR_ASCII) &&
            idx < so->length) {
            f->sp -= 2;
            f->stack[f->sp++] = v_int((unsigned char)so->text[idx]);
            return 1;
        }
        Obj *arr = NULL; int coder = 0;
        if (string_raw_bytes(vm, so, &arr, &coder)) {
            if (coder == 0 && idx < arr->length) {
                f->sp -= 2;
                f->stack[f->sp++] = v_int(arr->ints[idx] & 0xFF);
                return 1;
            }
            return 0;
        }
        if (!string_is_object(so)) return 0;
        const char *s = value_as_string(vm, &recv);
        if (!s) return 0;
        size_t len = 0;
        while (s[len]) {
            if ((unsigned char)s[len] >= 0x80) return 0;
            len++;
        }
        if ((size_t)idx >= len) return 0; /* 越界交由原方法抛异常 */
        f->sp -= 2;
        f->stack[f->sp++] = v_int((unsigned char)s[idx]);
        return 1;
    }

    if (!owner_is_str && svop != SVO_EQUALS) return 0;

    {
        int is_case = (svop == SVO_TOUPPER || svop == SVO_TOLOWER);
        int case_desc_ok = (argc == 0) || (argc == 1);
        if (is_case && case_desc_ok) {
        int to_upper = (svop == SVO_TOUPPER);
        Value recv = f->stack[f->sp - 1 - argc];
        if (recv.kind == VAL_NULL) return throw_null_pointer(vm, call_pc) == 0 ? 1 : -1;
        if (argc == 1 && !locale_is_standard_ascii(vm, f->stack[f->sp - 1])) return 0;
        const char *s = value_as_string(vm, &recv);
        if (!s) return 0;
        size_t len = 0;
        int changed = 0;
        while (s[len]) {
            unsigned char c = (unsigned char)s[len];
            if (c >= 0x80) return 0;
            if (to_upper ? (c >= 'a' && c <= 'z') : (c >= 'A' && c <= 'Z')) changed = 1;
            len++;
        }
        if (!changed) {
            f->sp -= argc + 1;
            f->stack[f->sp++] = recv;
            return 1;
        }
        char sbuf[256];
        char *buf = (len < sizeof(sbuf)) ? sbuf : malloc(len + 1);
        if (!buf) return -1;
        for (size_t i = 0; i < len; i++) {
            unsigned char c = (unsigned char)s[i];
            if (to_upper && c >= 'a' && c <= 'z') c = (unsigned char)(c - 32);
            else if (!to_upper && c >= 'A' && c <= 'Z') c = (unsigned char)(c + 32);
            buf[i] = (char)c;
        }
        buf[len] = '\0';
        int nh = string_alloc(vm, buf, len);
        if (buf != sbuf) free(buf);
        if (nh < 0) return -1;
        f->sp -= argc + 1;
        f->stack[f->sp++] = v_ref(nh);
        return 1;
        }
    }

    if (SV_NAME_IS(SVO_EQUALS, "equals") && argc == 1 &&
        SV_DESC_IS(SVO_EQUALS, "(Ljava/lang/Object;)Z") == 0) {
        Value arg = f->stack[f->sp - 1];
        Value recv = f->stack[f->sp - 2];
        if (recv.kind == VAL_NULL) {
            if (!owner_is_str) return 0;
            int rc = throw_null_pointer(vm, call_pc);
            return rc == 0 ? 1 : -1;
        }
        if (recv.kind != VAL_REF) return 0;
        Obj *so = heap_get(vm, recv.data);
        if (!string_is_object(so)) return 0;
        int equal = 0;
        if (arg.kind == VAL_REF && recv.data == arg.data) {
            equal = 1;
        } else if (arg.kind == VAL_REF) {
            Obj *ao = heap_get(vm, arg.data);
            if (string_is_object(ao)) {
                Obj *sa = NULL, *aa = NULL;
                int sc = 0, ac = 0;
                if (string_raw_bytes(vm, so, &sa, &sc) &&
                    string_raw_bytes(vm, ao, &aa, &ac)) {
                    if (sc == ac && sa->length == aa->length) {
                        equal = sa->length == 0 ||
                                memcmp(sa->ints, aa->ints,
                                       (size_t)sa->length * sizeof(int32_t)) == 0;
                    }
                } else {
                    const char *a = value_as_string(vm, &recv);
                    const char *b = value_as_string(vm, &arg);
                    if (a && b) equal = strcmp(a, b) == 0;
                    else return 0;
                }
            }
        }
        f->sp -= 2;
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_int(equal);
        return 1;
    }

    if (SV_NAME_IS(SVO_ENDSWITH, "endsWith") && argc == 1 &&
        SV_DESC_IS(SVO_ENDSWITH, "(Ljava/lang/String;)Z") == 0) {
        Value suf = f->stack[f->sp - 1];
        Value recv = f->stack[f->sp - 2];
        if (recv.kind == VAL_NULL || suf.kind == VAL_NULL) {
            int rc = throw_null_pointer(vm, call_pc);
            return rc == 0 ? 1 : -1;
        }
        Obj *so = (recv.kind == VAL_REF) ? heap_get(vm, recv.data) : NULL;
        Obj *po = (suf.kind == VAL_REF) ? heap_get(vm, suf.data) : NULL;
        Obj *sa = NULL, *pa = NULL; int sc = 0, pc2 = 0;
        if (string_raw_bytes(vm, so, &sa, &sc) && string_raw_bytes(vm, po, &pa, &pc2) &&
            sc == 0 && pc2 == 0) {
            int yes = 0;
            if (sa->length >= pa->length) {
                int32_t off = sa->length - pa->length;
                yes = pa->length == 0 ||
                      memcmp(sa->ints + off, pa->ints,
                             (size_t)pa->length * sizeof(int32_t)) == 0;
            }
            f->sp -= 2;
            f->stack[f->sp++] = v_int(yes);
            return 1;
        }
        return 0;
    }

    if (SV_NAME_IS(SVO_INDEXOFS, "indexOf") &&
        (SV_DESC_IS(SVO_INDEXOFS, "(Ljava/lang/String;)I") == 0 ||
         SV_DESC_IS(SVO_INDEXOFS, "(Ljava/lang/String;I)I") == 0)) {
        int has_from = (argc == 2);
        Value strv = f->stack[f->sp - 1 - (has_from ? 1 : 0)];
        Value recv = f->stack[f->sp - 1 - argc];
        if (recv.kind == VAL_NULL || strv.kind == VAL_NULL) {
            int rc = throw_null_pointer(vm, call_pc);
            return rc == 0 ? 1 : -1;
        }
        int32_t from = 0;
        if (has_from && value_as_int(&f->stack[f->sp - 1], &from) != 0) return 0;
        Obj *so = (recv.kind == VAL_REF) ? heap_get(vm, recv.data) : NULL;
        Obj *po = (strv.kind == VAL_REF) ? heap_get(vm, strv.data) : NULL;
        Obj *sa = NULL, *pa = NULL; int sc = 0, pc2 = 0;
        if (string_raw_bytes(vm, so, &sa, &sc) && string_raw_bytes(vm, po, &pa, &pc2) &&
            sc == 0 && pc2 == 0) {
            if (from < 0) from = 0;
            int32_t slen = sa->length, plen = pa->length;
            int32_t res = -1;
            if (plen == 0) {
                res = (from > slen) ? slen : from;
            } else if (from <= slen - plen) {
                int c0 = pa->ints[0] & 0xFF;
                int32_t max = slen - plen;
                const int32_t *sp_p = sa->ints, *pp_p = pa->ints;
                size_t tail_bytes = (size_t)(plen - 1) * sizeof(int32_t);
                for (int32_t i = from; i <= max; i++) {
                    if ((sp_p[i] & 0xFF) == c0 &&
                        (tail_bytes == 0 ||
                         memcmp(sp_p + i + 1, pp_p + 1, tail_bytes) == 0)) {
                        res = i;
                        break;
                    }
                }
            }
            f->sp -= argc + 1;
            f->stack[f->sp++] = v_int(res);
            return 1;
        }
        return 0;
    }

    if (SV_NAME_IS(SVO_STARTSWITH, "startsWith") &&
        (SV_DESC_IS(SVO_STARTSWITH, "(Ljava/lang/String;)Z") == 0 ||
         SV_DESC_IS(SVO_STARTSWITH, "(Ljava/lang/String;I)Z") == 0)) {
        int has_off = argc == 2;
        if ((!has_off && argc != 1) || (has_off && argc != 2)) return 0;

        Value offv;
        Value pref;
        Value recv;
        if (has_off) {
            offv = f->stack[f->sp - 1];
            pref = f->stack[f->sp - 2];
            recv = f->stack[f->sp - 3];
        } else {
            pref = f->stack[f->sp - 1];
            recv = f->stack[f->sp - 2];
            offv = v_int(0);
        }
        if (recv.kind == VAL_NULL) {
            int rc = throw_null_pointer(vm, call_pc);
            return rc == 0 ? 1 : -1;
        }
        if (pref.kind == VAL_NULL) {
            int rc = throw_null_pointer(vm, call_pc);
            return rc == 0 ? 1 : -1;
        }
        int32_t off = 0;
        if (has_off && value_as_int(&offv, &off) != 0) return 0;

        Obj *so = (recv.kind == VAL_REF) ? heap_get(vm, recv.data) : NULL;
        Obj *po = (pref.kind == VAL_REF) ? heap_get(vm, pref.data) : NULL;
        Obj *sa = NULL, *pa = NULL;
        int sc = 0, pc2 = 0;
        if (string_raw_bytes(vm, so, &sa, &sc) &&
            string_raw_bytes(vm, po, &pa, &pc2) && sc == 0 && pc2 == 0) {
            int yes = 0;
            if (off >= 0 && pa->length <= sa->length &&
                off <= sa->length - pa->length) {
                yes = pa->length == 0 ||
                      memcmp(sa->ints + off, pa->ints,
                             (size_t)pa->length * sizeof(int32_t)) == 0;
            }
            f->sp -= argc + 1;
            if (f->sp >= f->stack_cap) return -1;
            f->stack[f->sp++] = v_int(yes);
            return 1;
        }

        const char *s = value_as_string(vm, &recv);
        const char *p = value_as_string(vm, &pref);
        if (!s || !p) return 0;
        size_t slen = strlen(s);
        size_t plen = strlen(p);
        int ascii = 1;
        for (size_t i = 0; i < slen; i++)
            if ((unsigned char)s[i] >= 0x80) { ascii = 0; break; }

        int yes = 0;
        if (off < 0 || (ascii && (size_t)off > slen)) {
            yes = 0;
        } else if (off == 0) {
            yes = slen >= plen && memcmp(s, p, plen) == 0;
        } else if (ascii) {
            size_t start = (size_t)off;
            yes = slen - start >= plen && memcmp(s + start, p, plen) == 0;
        } else {
            return 0;
        }

        f->sp -= argc + 1;
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_int(yes);
        return 1;
    }

    if (SV_NAME_IS(SVO_INDEXOFI, "indexOf") &&
        (SV_DESC_IS(SVO_INDEXOFI, "(I)I") == 0 || SV_DESC_IS(SVO_INDEXOFI, "(II)I") == 0)) {
        int from_arg = argc == 2;
        if ((!from_arg && argc != 1) || (from_arg && argc != 2)) return 0;

        Value chv = f->stack[f->sp - 1 - (from_arg ? 1 : 0)];
        Value recv = f->stack[f->sp - 1 - argc];
        Value fromv = from_arg ? f->stack[f->sp - 1] : v_int(0);
        if (recv.kind == VAL_NULL) {
            int rc = throw_null_pointer(vm, call_pc);
            return rc == 0 ? 1 : -1;
        }
        int32_t ch = 0, from = 0;
        if (value_as_int(&chv, &ch) != 0) return 0;
        if (from_arg && value_as_int(&fromv, &from) != 0) return 0;

        Obj *so = (recv.kind == VAL_REF) ? heap_get(vm, recv.data) : NULL;
        Obj *sa = NULL;
        int sc = 0;
        if (string_raw_bytes(vm, so, &sa, &sc) && sc == 0) {
            int32_t result = -1;
            if (from < 0) from = 0;
            if (ch >= 0 && ch <= 0xFF && from < sa->length) {
                const int32_t *p = sa->ints;
                for (int32_t i = from; i < sa->length; i++) {
                    if ((p[i] & 0xFF) == ch) { result = i; break; }
                }
            }
            f->sp -= argc + 1;
            if (f->sp >= f->stack_cap) return -1;
            f->stack[f->sp++] = v_int(result);
            return 1;
        }

        const char *s = value_as_string(vm, &recv);
        if (!s) return 0;
        size_t len = strlen(s);
        for (size_t i = 0; i < len; i++)
            if ((unsigned char)s[i] >= 0x80) return 0;

        int32_t result = -1;
        if (from < 0) from = 0;
        if ((size_t)from <= len && ch >= 0 && ch <= 255) {
            const char *hit =
                (const char *)memchr(s + from, ch, len - (size_t)from);
            if (hit) result = (int32_t)(hit - s);
        }

        f->sp -= argc + 1;
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_int(result);
        return 1;
    }

    return 0;
}
#undef SV_NAME_IS
#undef SV_DESC_IS

/* 静态字符串/CHM 内建子操作编号：调用点首次进入时按 (owner,name,desc,argc)
   归类一次并缓存到 CpMethodRes.sv_tag，之后直接 switch 分支，不再逐次 strcmp。 */
enum {
    SSB_NONE = 0,
    SSB_UTF16_COMPRESS = 1,
    SSB_LAT1_REPLACE = 2,
    SSB_LAT1_CANENCODE,
    SSB_LAT1_HASHCODE,
    SSB_LAT1_EQUALS,
    SSB_LAT1_CHARAT,
    SSB_LAT1_INFLATE_C,
    SSB_LAT1_INFLATE_B,
    SSB_LAT1_TOUPPER,
    SSB_LAT1_TOLOWER,
    SSB_LAT1_INDEXOF_BII,
    SSB_LAT1_INDEXOF_BIBII,
    SSB_LAT1_INDEXOF_BB,
    SSB_LAT1_LASTINDEXOF_BII,
    SSB_LAT1_LASTINDEXOF_BIBII,
    SSB_LAT1_COMPARETO,
    SSB_LAT1_FIRST = SSB_LAT1_REPLACE,
    SSB_LAT1_LAST = SSB_LAT1_COMPARETO,
    SSB_CODING_HASNEG,
    SSB_CHM_SPREAD,
    SSB_CHM_TABAT,
    SSB_CHM_CASTABAT,
    SSB_CHM_SETTABAT,
    SSB_CHM_FIRST = SSB_CHM_SPREAD,
    SSB_CHM_LAST = SSB_CHM_SETTABAT
};

static uint16_t string_static_classify(const char *owner, const char *name,
                                       const char *desc, int argc) {
    if (!owner || !name || !desc) return 0;
    if (strcmp(owner, "java/lang/StringLatin1") == 0) {
        if (argc == 3 && strcmp(name, "replace") == 0 &&
            strcmp(desc, "([BCC)Ljava/lang/String;") == 0) return SSB_LAT1_REPLACE;
        if (argc == 1 && strcmp(name, "canEncode") == 0 &&
            strcmp(desc, "(I)Z") == 0) return SSB_LAT1_CANENCODE;
        if (argc == 1 && strcmp(name, "hashCode") == 0 &&
            strcmp(desc, "([B)I") == 0) return SSB_LAT1_HASHCODE;
        if (argc == 2 && strcmp(name, "equals") == 0 &&
            strcmp(desc, "([B[B)Z") == 0) return SSB_LAT1_EQUALS;
        if (argc == 2 && strcmp(name, "charAt") == 0 &&
            strcmp(desc, "([BI)C") == 0) return SSB_LAT1_CHARAT;
        if (argc == 5 && strcmp(name, "inflate") == 0 &&
            strcmp(desc, "([BI[CII)V") == 0) return SSB_LAT1_INFLATE_C;
        if (argc == 5 && strcmp(name, "inflate") == 0 &&
            strcmp(desc, "([BI[BII)V") == 0) return SSB_LAT1_INFLATE_B;
        if (argc == 3 && strcmp(desc, "(Ljava/lang/String;[BLjava/util/Locale;)Ljava/lang/String;") == 0) {
            if (strcmp(name, "toUpperCase") == 0) return SSB_LAT1_TOUPPER;
            if (strcmp(name, "toLowerCase") == 0) return SSB_LAT1_TOLOWER;
        }
        if (strcmp(name, "indexOf") == 0) {
            if (argc == 3 && strcmp(desc, "([BII)I") == 0) return SSB_LAT1_INDEXOF_BII;
            if (argc == 5 && strcmp(desc, "([BI[BII)I") == 0) return SSB_LAT1_INDEXOF_BIBII;
            if (argc == 2 && strcmp(desc, "([B[B)I") == 0) return SSB_LAT1_INDEXOF_BB;
        }
        if (strcmp(name, "lastIndexOf") == 0) {
            if (argc == 3 && strcmp(desc, "([BII)I") == 0) return SSB_LAT1_LASTINDEXOF_BII;
            if (argc == 5 && strcmp(desc, "([BI[BII)I") == 0) return SSB_LAT1_LASTINDEXOF_BIBII;
        }
        if (strcmp(name, "compareTo") == 0 &&
            ((argc == 2 && strcmp(desc, "([B[B)I") == 0) ||
             (argc == 4 && strcmp(desc, "([B[BII)I") == 0))) return SSB_LAT1_COMPARETO;
        return 0;
    }
    if (strcmp(owner, "java/lang/StringUTF16") == 0) {
        if (argc == 3 && strcmp(name, "compress") == 0 &&
            strcmp(desc, "([CII)[B") == 0) return SSB_UTF16_COMPRESS;
        return 0;
    }
    if (strcmp(owner, "java/lang/StringCoding") == 0) {
        if (argc == 3 && strcmp(name, "hasNegatives") == 0 &&
            strcmp(desc, "([BII)Z") == 0) return SSB_CODING_HASNEG;
        return 0;
    }
    if (strcmp(owner, "java/util/concurrent/ConcurrentHashMap") == 0) {
        if (argc == 1 && strcmp(name, "spread") == 0 &&
            strcmp(desc, "(I)I") == 0) return SSB_CHM_SPREAD;
        if (argc == 2 && strcmp(name, "tabAt") == 0 &&
            strcmp(desc, "([Ljava/util/concurrent/ConcurrentHashMap$Node;I)Ljava/util/concurrent/ConcurrentHashMap$Node;") == 0)
            return SSB_CHM_TABAT;
        if (argc == 4 && strcmp(name, "casTabAt") == 0 &&
            strcmp(desc, "([Ljava/util/concurrent/ConcurrentHashMap$Node;ILjava/util/concurrent/ConcurrentHashMap$Node;Ljava/util/concurrent/ConcurrentHashMap$Node;)Z") == 0)
            return SSB_CHM_CASTABAT;
        if (argc == 3 && strcmp(name, "setTabAt") == 0 &&
            strcmp(desc, "([Ljava/util/concurrent/ConcurrentHashMap$Node;ILjava/util/concurrent/ConcurrentHashMap$Node;)V") == 0)
            return SSB_CHM_SETTABAT;
        return 0;
    }
    return 0;
}

/* String 包内静态压缩/替换方法的窄形态快速实现。
   只处理启动期最常见的 Latin1 路径；遇到 UTF-16 膨胀、越界或无法确认的
   数组表示时返回 0，由 JDK 原方法完成异常和完整编码语义。 */
int string_static_builtin(Vm *vm, Frame *f, const char *owner,
                                 const char *name, const char *desc,
                                 int argc, uint16_t *tagp) {
    uint16_t tag = tagp ? *tagp : 0;
    if (tag == SV_TAG_DEAD) return 0;
    if (tag == 0) {
        tag = string_static_classify(owner, name, desc, argc);
        if (tag == 0) tag = SV_TAG_DEAD;
        if (tagp) *tagp = tag;
        if (tag == SV_TAG_DEAD) return 0;
    }
    int owner_is_latin1 = (tag >= SSB_LAT1_FIRST && tag <= SSB_LAT1_LAST);
    int owner_is_chm = (tag >= SSB_CHM_FIRST && tag <= SSB_CHM_LAST);
    (void)owner_is_latin1;
    (void)owner_is_chm;
    if (tag == SSB_UTF16_COMPRESS) {
        Value lenv = f->stack[f->sp - 1];
        Value offv = f->stack[f->sp - 2];
        Value arrv = f->stack[f->sp - 3];
        int32_t len = 0, off = 0;
        if (value_as_int(&lenv, &len) != 0 || value_as_int(&offv, &off) != 0)
            return 0;
        if (arrv.kind != VAL_REF || off < 0 || len < 0) return 0;
        Obj *arr = heap_get(vm, arrv.data);
        if (!arr || arr->kind != OBJ_CHAR_ARRAY || !arr->ints) return 0;
        if ((int64_t)off + len > arr->length) return 0;

        for (int32_t i = 0; i < len; i++) {
            if (((uint32_t)arr->ints[off + i] & 0xFFFFu) > 0xFFu)
                return 0;
        }

        int out_h = heap_alloc(vm, OBJ_BYTE_ARRAY);
        if (out_h < 0) return -1;
        Obj *out = &(*heap_at(vm, out_h));
        out->length = len;
        out->ints = (int32_t *)vm_arena_alloc(vm, (size_t)(len > 0 ? len : 1) * sizeof(int32_t));
        out->text_owned |= OBJ_FLAG_DATA_ARENA;
        if (!out->ints) return -1;
        for (int32_t i = 0; i < len; i++)
            out->ints[i] = arr->ints[off + i] & 0xFF;

        f->sp -= 3;
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_ref(out_h);
        return 1;
    }

    if (tag == SSB_LAT1_REPLACE) {
        Value newv = f->stack[f->sp - 1];
        Value oldv = f->stack[f->sp - 2];
        Value arrv = f->stack[f->sp - 3];
        int32_t oldc = 0, newc = 0;
        if (value_as_int(&oldv, &oldc) != 0 || value_as_int(&newv, &newc) != 0)
            return 0;
        if (arrv.kind != VAL_REF || oldc < 0 || newc < 0 ||
            oldc > 0xFFFF || newc > 0xFF)
            return 0;
        Obj *arr = heap_get(vm, arrv.data);
        if (!arr || arr->kind != OBJ_BYTE_ARRAY || !arr->ints || arr->length < 0)
            return 0;

        int32_t len = arr->length;
        int32_t first = -1;
        for (int32_t i = 0; i < len; i++) {
            if ((arr->ints[i] & 0xFF) == oldc) { first = i; break; }
        }
        if (first < 0) return 0;

        int32_t *units = malloc((size_t)(len > 0 ? len : 1) * sizeof(int32_t));
        if (!units) return -1;
        for (int32_t i = 0; i < len; i++) {
            int32_t c = arr->ints[i] & 0xFF;
            units[i] = (c == oldc) ? newc : c;
        }
        int str_h = string_alloc_from_units(vm, units, len);
        free(units);
        if (str_h < 0) return -1;

        f->sp -= 3;
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_ref(str_h);
        return 1;
    }

    if (owner_is_latin1) {
        if (tag == SSB_LAT1_CANENCODE) {
            int32_t cp = 0;
            if (value_as_int(&f->stack[f->sp - 1], &cp) != 0) return 0;
            f->stack[f->sp - 1] = v_int((((uint32_t)cp >> 8) == 0) ? 1 : 0);
            return 1;
        }
        if (tag == SSB_LAT1_HASHCODE) {
            Value av = f->stack[f->sp - 1];
            if (av.kind != VAL_REF) return 0;
            Obj *arr = heap_get(vm, av.data);
            if (!arr || arr->kind != OBJ_BYTE_ARRAY || !arr->ints || arr->length < 0) return 0;
            uint32_t h = 0;
            const int32_t *p = arr->ints;
            int32_t n = arr->length;
            for (int32_t i = 0; i < n; i++) h = 31u * h + (uint32_t)(p[i] & 0xFF);
            f->stack[f->sp - 1] = v_int((int32_t)h);
            return 1;
        }
        if (tag == SSB_LAT1_EQUALS) {
            Value bv = f->stack[f->sp - 1];
            Value av = f->stack[f->sp - 2];
            if (av.kind != VAL_REF || bv.kind != VAL_REF) return 0;
            if (av.data == bv.data) {
                f->sp -= 2;
                f->stack[f->sp++] = v_int(1);
                return 1;
            }
            Obj *a = heap_get(vm, av.data);
            Obj *b = heap_get(vm, bv.data);
            if (!a || !b || a->kind != OBJ_BYTE_ARRAY || b->kind != OBJ_BYTE_ARRAY ||
                !a->ints || !b->ints) return 0;
            int eq = (a->length == b->length);
            if (eq) {
                for (int32_t i = 0; i < a->length; i++) {
                    if ((a->ints[i] & 0xFF) != (b->ints[i] & 0xFF)) { eq = 0; break; }
                }
            }
            f->sp -= 2;
            f->stack[f->sp++] = v_int(eq);
            return 1;
        }
        if (tag == SSB_LAT1_CHARAT) {
            Value iv = f->stack[f->sp - 1];
            Value av = f->stack[f->sp - 2];
            int32_t idx = 0;
            if (av.kind != VAL_REF || value_as_int(&iv, &idx) != 0 || idx < 0) return 0;
            Obj *arr = heap_get(vm, av.data);
            if (!arr || arr->kind != OBJ_BYTE_ARRAY || !arr->ints || idx >= arr->length) return 0;
            f->sp -= 2;
            f->stack[f->sp++] = v_int(arr->ints[idx] & 0xFF);
            return 1;
        }
        if (tag == SSB_LAT1_INFLATE_C) {
            int32_t len = 0, doff = 0, soff = 0;
            if (value_as_int(&f->stack[f->sp - 1], &len) != 0 ||
                value_as_int(&f->stack[f->sp - 2], &doff) != 0 ||
                value_as_int(&f->stack[f->sp - 4], &soff) != 0) return 0;
            Value dv = f->stack[f->sp - 3];
            Value sv = f->stack[f->sp - 5];
            if (sv.kind != VAL_REF || dv.kind != VAL_REF || soff < 0 || doff < 0 || len < 0) return 0;
            Obj *sa = heap_get(vm, sv.data);
            Obj *da = heap_get(vm, dv.data);
            if (!sa || !da || sa->kind != OBJ_BYTE_ARRAY || da->kind != OBJ_CHAR_ARRAY ||
                !sa->ints || !da->ints) return 0;
            if ((int64_t)soff + len > sa->length || (int64_t)doff + len > da->length) return 0;
            for (int32_t i = 0; i < len; i++) da->ints[doff + i] = sa->ints[soff + i] & 0xFF;
            f->sp -= 5;
            return 1;
        }
        if (tag == SSB_LAT1_INFLATE_B) {
            int32_t len = 0, doff = 0, soff = 0;
            if (value_as_int(&f->stack[f->sp - 1], &len) != 0 ||
                value_as_int(&f->stack[f->sp - 2], &doff) != 0 ||
                value_as_int(&f->stack[f->sp - 4], &soff) != 0) return 0;
            Value dv = f->stack[f->sp - 3];
            Value sv = f->stack[f->sp - 5];
            if (sv.kind != VAL_REF || dv.kind != VAL_REF || soff < 0 || doff < 0 || len < 0) return 0;
            Obj *sa = heap_get(vm, sv.data);
            Obj *da = heap_get(vm, dv.data);
            if (!sa || !da || sa->kind != OBJ_BYTE_ARRAY || da->kind != OBJ_BYTE_ARRAY ||
                !sa->ints || !da->ints) return 0;
            if ((int64_t)soff + len > sa->length || ((int64_t)doff + len) * 2 > da->length) return 0;
            for (int32_t i = 0; i < len; i++) {
                int32_t dbi = (doff + i) * 2;
                da->ints[dbi] = sa->ints[soff + i] & 0xFF;
                da->ints[dbi + 1] = 0;
            }
            f->sp -= 5;
            return 1;
        }
        if (tag == SSB_LAT1_TOUPPER || tag == SSB_LAT1_TOLOWER) {
            int to_upper = (tag == SSB_LAT1_TOUPPER);
            Value loc = f->stack[f->sp - 1];
            Value av = f->stack[f->sp - 2];
            Value strv = f->stack[f->sp - 3];
            if (av.kind != VAL_REF || strv.kind != VAL_REF) return 0;
            if (!locale_is_standard_ascii(vm, loc)) return 0;
            Obj *arr = heap_get(vm, av.data);
            if (!arr || arr->kind != OBJ_BYTE_ARRAY || !arr->ints || arr->length < 0) return 0;
            int32_t len = arr->length;
            int changed = 0;
            for (int32_t i = 0; i < len; i++) {
                int c = arr->ints[i] & 0xFF;
                if (c >= 0x80) return 0;
                if (to_upper ? (c >= 'a' && c <= 'z') : (c >= 'A' && c <= 'Z')) changed = 1;
            }
            if (!changed) {
                f->sp -= 3;
                f->stack[f->sp++] = strv;
                return 1;
            }
            char sbuf[256];
            char *buf = ((size_t)len < sizeof(sbuf)) ? sbuf : malloc((size_t)len + 1);
            if (!buf) return -1;
            for (int32_t i = 0; i < len; i++) {
                int c = arr->ints[i] & 0xFF;
                if (to_upper && c >= 'a' && c <= 'z') c -= 32;
                else if (!to_upper && c >= 'A' && c <= 'Z') c += 32;
                buf[i] = (char)c;
            }
            buf[len] = '\0';
            int nh = string_alloc(vm, buf, (size_t)len);
            if (buf != sbuf) free(buf);
            if (nh < 0) return -1;
            f->sp -= 3;
            f->stack[f->sp++] = v_ref(nh);
            return 1;
        }
        if (tag >= SSB_LAT1_INDEXOF_BII && tag <= SSB_LAT1_INDEXOF_BB) {
            if (tag == SSB_LAT1_INDEXOF_BII) {
                int32_t from = 0, ch = 0;
                if (value_as_int(&f->stack[f->sp - 1], &from) != 0 ||
                    value_as_int(&f->stack[f->sp - 2], &ch) != 0) return 0;
                Value av = f->stack[f->sp - 3];
                if (av.kind != VAL_REF) return 0;
                Obj *arr = heap_get(vm, av.data);
                if (!arr || arr->kind != OBJ_BYTE_ARRAY || (arr->length > 0 && !arr->ints)) return 0;
                int32_t res = -1;
                if ((uint32_t)ch <= 0xFFu) {
                    if (from < 0) from = 0;
                    const int32_t *p = arr->ints;
                    int32_t n = arr->length;
                    for (int32_t i = from; i < n; i++) {
                        if ((p[i] & 0xFF) == ch) { res = i; break; }
                    }
                }
                f->sp -= 3;
                f->stack[f->sp++] = v_int(res);
                return 1;
            }
            if (tag == SSB_LAT1_INDEXOF_BIBII) {
                int32_t from = 0, scnt = 0, vcnt = 0;
                if (value_as_int(&f->stack[f->sp - 1], &from) != 0 ||
                    value_as_int(&f->stack[f->sp - 2], &scnt) != 0 ||
                    value_as_int(&f->stack[f->sp - 4], &vcnt) != 0) return 0;
                Value sv = f->stack[f->sp - 3];
                Value vv = f->stack[f->sp - 5];
                if (vv.kind != VAL_REF || sv.kind != VAL_REF) return 0;
                Obj *va = heap_get(vm, vv.data);
                Obj *sa = heap_get(vm, sv.data);
                if (!va || !sa || va->kind != OBJ_BYTE_ARRAY || sa->kind != OBJ_BYTE_ARRAY) return 0;
                if (vcnt < 0 || vcnt > va->length || scnt <= 0 || scnt > sa->length) return 0;
                if (from < 0) from = 0;
                int32_t res = -1;
                if (from <= vcnt - scnt && va->ints && sa->ints) {
                    int c0 = sa->ints[0] & 0xFF;
                    int32_t max = vcnt - scnt;
                    const int32_t *vp = va->ints, *sp_p = sa->ints;
                    for (int32_t i = from; i <= max; i++) {
                        if ((vp[i] & 0xFF) == c0) {
                            int32_t j = 1;
                            while (j < scnt && ((vp[i + j] ^ sp_p[j]) & 0xFF) == 0) j++;
                            if (j == scnt) { res = i; break; }
                        }
                    }
                }
                f->sp -= 5;
                f->stack[f->sp++] = v_int(res);
                return 1;
            }
            if (tag == SSB_LAT1_INDEXOF_BB) {
                Value sv = f->stack[f->sp - 1];
                Value vv = f->stack[f->sp - 2];
                if (vv.kind != VAL_REF || sv.kind != VAL_REF) return 0;
                Obj *va = heap_get(vm, vv.data);
                Obj *sa = heap_get(vm, sv.data);
                if (!va || !sa || va->kind != OBJ_BYTE_ARRAY || sa->kind != OBJ_BYTE_ARRAY) return 0;
                int32_t vcnt = va->length, scnt = sa->length, res = -1;
                if (scnt == 0) {
                    res = 0;
                } else if (scnt <= vcnt && va->ints && sa->ints) {
                    int c0 = sa->ints[0] & 0xFF;
                    int32_t max = vcnt - scnt;
                    const int32_t *vp = va->ints, *sp_p = sa->ints;
                    for (int32_t i = 0; i <= max; i++) {
                        if ((vp[i] & 0xFF) == c0) {
                            int32_t j = 1;
                            while (j < scnt && ((vp[i + j] ^ sp_p[j]) & 0xFF) == 0) j++;
                            if (j == scnt) { res = i; break; }
                        }
                    }
                }
                f->sp -= 2;
                f->stack[f->sp++] = v_int(res);
                return 1;
            }
        }
        if (tag >= SSB_LAT1_LASTINDEXOF_BII && tag <= SSB_LAT1_LASTINDEXOF_BIBII) {
            if (tag == SSB_LAT1_LASTINDEXOF_BII) {
                int32_t from = 0, ch = 0;
                if (value_as_int(&f->stack[f->sp - 1], &from) != 0 ||
                    value_as_int(&f->stack[f->sp - 2], &ch) != 0) return 0;
                Value av = f->stack[f->sp - 3];
                if (av.kind != VAL_REF) return 0;
                Obj *arr = heap_get(vm, av.data);
                if (!arr || arr->kind != OBJ_BYTE_ARRAY || (arr->length > 0 && !arr->ints)) return 0;
                int32_t res = -1;
                if ((uint32_t)ch <= 0xFFu) {
                    int32_t i = from < arr->length - 1 ? from : arr->length - 1;
                    const int32_t *p = arr->ints;
                    for (; i >= 0; i--) {
                        if ((p[i] & 0xFF) == ch) { res = i; break; }
                    }
                }
                f->sp -= 3;
                f->stack[f->sp++] = v_int(res);
                return 1;
            }
            if (tag == SSB_LAT1_LASTINDEXOF_BIBII) {
                int32_t from = 0, scnt = 0, vcnt = 0;
                if (value_as_int(&f->stack[f->sp - 1], &from) != 0 ||
                    value_as_int(&f->stack[f->sp - 2], &scnt) != 0 ||
                    value_as_int(&f->stack[f->sp - 4], &vcnt) != 0) return 0;
                Value sv = f->stack[f->sp - 3];
                Value vv = f->stack[f->sp - 5];
                if (vv.kind != VAL_REF || sv.kind != VAL_REF) return 0;
                Obj *va = heap_get(vm, vv.data);
                Obj *sa = heap_get(vm, sv.data);
                if (!va || !sa || va->kind != OBJ_BYTE_ARRAY || sa->kind != OBJ_BYTE_ARRAY) return 0;
                if (vcnt < 0 || vcnt > va->length || scnt <= 0 || scnt > sa->length) return 0;
                int32_t right = vcnt - scnt;
                if (from > right) from = right;
                int32_t res = -1;
                if (from >= 0 && va->ints && sa->ints) {
                    int clast = sa->ints[scnt - 1] & 0xFF;
                    int32_t min = scnt - 1;
                    const int32_t *vp = va->ints, *sp_p = sa->ints;
                    for (int32_t i = min + from; i >= min; i--) {
                        if ((vp[i] & 0xFF) == clast) {
                            int32_t start = i - scnt + 1;
                            int32_t j = 0;
                            while (j < scnt - 1 && ((vp[start + j] ^ sp_p[j]) & 0xFF) == 0) j++;
                            if (j == scnt - 1) { res = start; break; }
                        }
                    }
                }
                f->sp -= 5;
                f->stack[f->sp++] = v_int(res);
                return 1;
            }
        }
        if (tag == SSB_LAT1_COMPARETO) {
            int32_t len1 = 0, len2 = 0;
            Value av, bv;
            if (argc == 4) {
                if (value_as_int(&f->stack[f->sp - 1], &len2) != 0 ||
                    value_as_int(&f->stack[f->sp - 2], &len1) != 0) return 0;
                bv = f->stack[f->sp - 3];
                av = f->stack[f->sp - 4];
            } else {
                bv = f->stack[f->sp - 1];
                av = f->stack[f->sp - 2];
            }
            if (av.kind != VAL_REF || bv.kind != VAL_REF) return 0;
            Obj *a = heap_get(vm, av.data);
            Obj *b = heap_get(vm, bv.data);
            if (!a || !b || a->kind != OBJ_BYTE_ARRAY || b->kind != OBJ_BYTE_ARRAY) return 0;
            if (argc == 2) { len1 = a->length; len2 = b->length; }
            else if (len1 < 0 || len1 > a->length || len2 < 0 || len2 > b->length) return 0;
            int32_t lim = len1 < len2 ? len1 : len2;
            int32_t cmp = len1 - len2;
            const int32_t *pa = a->ints, *pb = b->ints;
            for (int32_t k = 0; k < lim; k++) {
                int c1 = pa[k] & 0xFF, c2 = pb[k] & 0xFF;
                if (c1 != c2) { cmp = c1 - c2; break; }
            }
            f->sp -= argc;
            f->stack[f->sp++] = v_int(cmp);
            return 1;
        }
    }

    if (tag == SSB_CODING_HASNEG) {
        int32_t len = 0, off = 0;
        if (value_as_int(&f->stack[f->sp - 1], &len) != 0 ||
            value_as_int(&f->stack[f->sp - 2], &off) != 0) return 0;
        Value av = f->stack[f->sp - 3];
        if (av.kind != VAL_REF) return 0;
        Obj *arr = heap_get(vm, av.data);
        if (!arr || arr->kind != OBJ_BYTE_ARRAY || off < 0 || len < 0 ||
            (int64_t)off + len > arr->length) return 0;
        uint32_t acc = 0;
        const int32_t *p = arr->ints;
        int32_t end = off + len;
        for (int32_t i = off; i < end; i++) acc |= (uint32_t)p[i];
        int neg = (acc & 0x80u) != 0;
        f->sp -= 3;
        f->stack[f->sp++] = v_int(neg);
        return 1;
    }

    if (owner_is_chm) {
        if (tag == SSB_CHM_SPREAD) {
            int32_t h = 0;
            if (value_as_int(&f->stack[f->sp - 1], &h) != 0) return 0;
            uint32_t u = (uint32_t)h;
            f->stack[f->sp - 1] = v_int((int32_t)((u ^ (u >> 16)) & 0x7fffffffU));
            return 1;
        }
        if (tag == SSB_CHM_TABAT) {
            int32_t idx = 0;
            if (value_as_int(&f->stack[f->sp - 1], &idx) != 0) return 0;
            Value tv = f->stack[f->sp - 2];
            if (tv.kind != VAL_REF) return 0;
            Obj *tab = heap_get(vm, tv.data);
            if (!tab || !obj_is_ref_array(tab->kind)) return 0;
            int32_t h0 = (tab->refs && idx >= 0 && idx < tab->length) ? tab->refs[idx] : -1;
            f->sp -= 2;
            f->stack[f->sp++] = (h0 >= 0) ? v_ref(h0) : v_null();
            return 1;
        }
        if (tag == SSB_CHM_CASTABAT) {
            int32_t idx = 0;
            if (value_as_int(&f->stack[f->sp - 3], &idx) != 0) return 0;
            Value tv = f->stack[f->sp - 4];
            if (tv.kind != VAL_REF) return 0;
            Obj *tab = heap_get(vm, tv.data);
            if (!tab || !obj_is_ref_array(tab->kind) || !tab->refs ||
                idx < 0 || idx >= tab->length) return 0;
            Value cv = f->stack[f->sp - 2];
            Value vv = f->stack[f->sp - 1];
            int32_t eh = (cv.kind == VAL_REF) ? cv.data : -1;
            int ok = (tab->refs[idx] == eh);
            if (ok) tab->refs[idx] = (vv.kind == VAL_REF) ? vv.data : -1;
            f->sp -= 4;
            f->stack[f->sp++] = v_int(ok ? 1 : 0);
            return 1;
        }
        if (tag == SSB_CHM_SETTABAT) {
            int32_t idx = 0;
            if (value_as_int(&f->stack[f->sp - 2], &idx) != 0) return 0;
            Value tv = f->stack[f->sp - 3];
            if (tv.kind != VAL_REF) return 0;
            Obj *tab = heap_get(vm, tv.data);
            if (!tab || !obj_is_ref_array(tab->kind) || !tab->refs ||
                idx < 0 || idx >= tab->length) return 0;
            Value vv = f->stack[f->sp - 1];
            tab->refs[idx] = (vv.kind == VAL_REF) ? vv.data : -1;
            f->sp -= 3;
            return 1;
        }
    }

    return 0;
}

int printstream_invoke(Vm *vm, Frame *f, const char *name,
                              const char *desc, int argc) {
    if (desc[0] != '(') return -1;
    int nl = strncmp(name, "println", 7) == 0;
    if (f->sp < argc + 1) return -1;
    Value recv = f->stack[f->sp - 1 - argc];
    FILE *out = printstream_out(vm, recv);
    if (argc > 0) {
        char type = desc[1];
        if (type == 'J') {
            int64_t lv = 0;
            if (pop_long(f, &lv) != 0) return -1;
            fprintf(out, "%" PRId64, lv);
        } else if (type == 'D') {
            double dv = 0;
            if (pop_double(f, &dv) != 0) return -1;
            char num[64];
            format_finite_float(num, sizeof(num), dv);
            fputs(num, out);
        } else if (type == 'F') {
            Value v = f->stack[--f->sp];
            float fv = 0;
            if (value_as_float(&v, &fv)) return -1;
            char num[64];
            format_finite_float(num, sizeof(num), (double)fv);
            fputs(num, out);
        } else {
            Value v = f->stack[--f->sp];
            if (native_put_value(vm, out, v, type) != 0) return -1;
        }
    }
    if (nl) fputc('\n', out);
    f->sp--;
    fflush(out);
    return 0;
}



/* 对齐 Spring Boot 默认 CONSOLE_LOG_PATTERN：
 * date level pid --- [thread] logger : message。logger 先按 Logback target=39
 * 做包名缩写，再按 %-40.40logger 的 40 字符窗口保留尾部并左填充。 */
static void csg_log_timestamp(char *out, size_t n) {
#if defined(_WIN32) || defined(__CYGWIN__)
    SYSTEMTIME lt;
    TIME_ZONE_INFORMATION tz;
    GetLocalTime(&lt);
    DWORD tzr = GetTimeZoneInformation(&tz);
    long bias = tz.Bias;
    if (tzr == TIME_ZONE_ID_DAYLIGHT) bias += tz.DaylightBias;
    else if (tzr == TIME_ZONE_ID_STANDARD) bias += tz.StandardBias;
    long off_min = -bias;
    if (off_min < -1440 || off_min > 1440) off_min = 0;
    char sign = off_min < 0 ? '-' : '+';
    if (off_min < 0) off_min = -off_min;
    snprintf(out, n, "%04d-%02d-%02dT%02d:%02d:%02d.%03d%c%02ld:%02ld",
             lt.wYear, lt.wMonth, lt.wDay, lt.wHour, lt.wMinute, lt.wSecond,
             lt.wMilliseconds, sign, off_min / 60, off_min % 60);
#else
    struct timespec ts;
    struct tm tmv;
    clock_gettime(CLOCK_REALTIME, &ts);
    localtime_r(&ts.tv_sec, &tmv);
    long off_sec = tmv.tm_gmtoff;
    char sign = off_sec < 0 ? '-' : '+';
    if (off_sec < 0) off_sec = -off_sec;
    snprintf(out, n, "%04d-%02d-%02dT%02d:%02d:%02d.%03d%c%02ld:%02ld",
             tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday,
             tmv.tm_hour, tmv.tm_min, tmv.tm_sec, (int)(ts.tv_nsec / 1000000),
             sign, off_sec / 3600, (off_sec % 3600) / 60);
#endif
}

unsigned long csg_log_pid(void) {
#if defined(_WIN32) || defined(__CYGWIN__)
    return (unsigned long)GetCurrentProcessId();
#else
    return (unsigned long)getpid();
#endif
}

void csg_log_working_dir(char *out, size_t n) {
    out[0] = 0;
#if defined(_WIN32) || defined(__CYGWIN__)
    DWORD len = GetCurrentDirectoryA((DWORD)n, out);
    if (len > 0 && len < n) return;
#else
    if (getcwd(out, n)) return;
#endif
    snprintf(out, n, ".");
}

void csg_log_source_location(Vm *vm, char *out, size_t n) {
    char raw[1024];
    out[0] = 0;
    raw[0] = 0;
    if (vm && vm->classpath && vm->classpath[0]) {
        size_t len = 0;
        while (vm->classpath[len] &&
#if defined(_WIN32) || defined(__CYGWIN__)
               vm->classpath[len] != ';'
#else
               vm->classpath[len] != ':'
#endif
               && len < sizeof(raw) - 1) {
            raw[len] = vm->classpath[len];
            len++;
        }
        raw[len] = 0;
    }
#if defined(_WIN32) || defined(__CYGWIN__)
    if (raw[0]) {
        char full[1024];
        DWORD r = GetFullPathNameA(raw, sizeof(full), full, NULL);
        if (r > 0 && r < sizeof(full)) {
            snprintf(out, n, "%s", full);
            return;
        }
    }
#else
    if (raw[0] && realpath(raw, out)) return;
#endif
    csg_log_working_dir(out, n);
}

static const char *csg_log_thread_name(Vm *vm, char *buf, size_t n) {
    snprintf(buf, n, "%s", "main");
#if defined(_WIN32) || defined(__CYGWIN__)
    CsgvThreadState *ts = csgv_tls_get();
    if (ts && ts->thread_obj >= 0) {
        Obj *to = heap_get(vm, ts->thread_obj);
        if (to && to->kind == OBJ_INSTANCE) {
            Value nv = obj_field_value_any(vm, to, "name");
            if (nv.kind == VAL_REF) {
                Obj *no = heap_get(vm, nv.data);
                if (no && string_is_object(no)) {
                    const char *s = value_as_string(vm, &nv);
                    if (s && *s && strcmp(s, "null") != 0) {
                        snprintf(buf, n, "%s", s);
                    }
                }
            }
        }
    }
#endif
    return buf;
}

static void csg_log_abbreviate_logger(const char *logger, char *out, size_t n) {
    char work[512];
    char full[640];
    char *seg[64];
    size_t lens[64];
    int shortened[64] = {0};
    int count = 0;
    size_t pos = 0;

    if (!logger || !*logger) logger = "unknown";
    snprintf(work, sizeof(work), "%s", logger);
    for (char *p = work; *p; p++) if (*p == '/') *p = '.';

    seg[count] = work;
    lens[count] = 0;
    for (char *p = work; *p; p++) {
        if (*p == '.') {
            lens[count] = (size_t)(p - seg[count]);
            if (count + 1 < (int)(sizeof(seg) / sizeof(seg[0]))) {
                count++;
                seg[count] = p + 1;
                lens[count] = 0;
            }
        }
    }
    /* 最后一段长度在循环中没有遇到点，需单独计算。 */
    lens[count] = strlen(seg[count]);
    count++;

    size_t total = (count > 0 ? (size_t)(count - 1) : 0);
    for (int i = 0; i < count; i++) total += lens[i];

    for (int i = 0; i < count - 1 && total > 39; i++) {
        if (lens[i] > 1) {
            total -= lens[i] - 1;
            shortened[i] = 1;
        }
    }

    pos = 0;
    for (int i = 0; i < count && pos + 2 < sizeof(full); i++) {
        if (i > 0) full[pos++] = '.';
        if (shortened[i]) {
            full[pos++] = seg[i][0];
        } else {
            size_t copy = lens[i];
            if (copy > sizeof(full) - pos - 1) copy = sizeof(full) - pos - 1;
            memcpy(full + pos, seg[i], copy);
            pos += copy;
        }
    }
    full[pos] = 0;

    const char *shown = full;
    size_t flen = strlen(full);
    if (flen > 40) shown = full + flen - 40;
    snprintf(out, n, "%-40s", shown);
}

void csg_log_emit(Vm *vm, Frame *f, const char *logger_hint,
                         const char *level, const char *msg) {
    char ts[48];
    char thread_buf[128];
    char logger_buf[80];
    const char *logger = logger_hint;
    const char *thread_name;
    unsigned long pid;

    if (!msg || !*msg) return;
    if (!logger && f && f->owner) logger = f->owner->name;
    csg_log_timestamp(ts, sizeof(ts));
    thread_name = csg_log_thread_name(vm, thread_buf, sizeof(thread_buf));
    csg_log_abbreviate_logger(logger, logger_buf, sizeof(logger_buf));
    pid = csg_log_pid();

    printf("%s %5s %5lu --- [%15s] %s : %s\n",
           ts, level ? level : "INFO", pid, thread_name, logger_buf, msg);
    fflush(stdout);
}
