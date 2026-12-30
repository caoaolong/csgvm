#include "vm_internal.h"
#include "csit.h"

int exec_loop(Vm *vm, int min_frames)
{
    static int s_hooks_ready = -1;
    static int g_sample = -1;
    static int s_no_typed = 0;
    if (__builtin_expect(s_hooks_ready < 0, 0))
    {
        s_no_typed = getenv("CSG_NO_TYPED") ? 1 : 0;
        g_sample = getenv("CSG_SAMPLE") ? 1 : 0;
        s_hooks_ready = 1;
    }
    const int any_slow_hook = g_sample | vm->trace;
#if CSIT_ARCH_X64
    /* CSIT 只在无逐条字节码钩子的普通执行下启用（--trace/逐指令采样需解释器可见） */
    const int csit_on = !any_slow_hook && csit_enabled();
#else
    const int csit_on = 0;
#endif
#if defined(_WIN32) || defined(__CYGWIN__)
    /* 线程身份在本次 exec_loop 激活期间不变：主线程不自我抢占，
       无需每条字节码都做一次 TlsGetValue。 */
    CsgvThreadState *_self_ts = csgv_tls_get();
    const int preempt_on = (_self_ts && _self_ts->vm == vm && !_self_ts->is_main);
#else
    const int preempt_on = 0;
#endif
    for (;;)
    {
        if (vm->frame_count <= min_frames)
            return 0;
#if defined(_WIN32) || defined(__CYGWIN__)
        if (__builtin_expect(preempt_on, 0))
        {
            if (vm->stopping)
                return 0;
            if (((++_self_ts->ticks & 1023) == 0) && vm_sched_quantum_expired(vm))
            {
                LONG _gen0 = g_vm_lock_gen;
                int _tk = vm_block_begin(vm);
                if (_tk)
                {
                    if (g_vm_waiters > 0)
                    {
                        int _spins = 0;
                        while (g_vm_lock_gen == _gen0 && g_vm_waiters > 0 && _spins++ < 64)
                            SwitchToThread();
                        if (g_vm_lock_gen == _gen0 && g_vm_waiters > 0)
                            Sleep(1);
                    }
                    else
                    {
                        Sleep(0);
                    }
                    vm_block_end(vm, _tk);
                }
            }
        }
#endif
        Frame *f = &vm->frames[vm->frame_count - 1];
        if (__builtin_expect((unsigned)f->sp > (unsigned)f->stack_cap, 0))
        {
            const char *mn = (f->method && f->clazz)
                                 ? cf_utf8(f->clazz, f->method->name_index)
                                 : NULL;
            fprintf(stderr, "csgv: operand stack overflow (sp=%d cap=%d method=%s pc=%u)\n",
                    f->sp, f->stack_cap, mn ? mn : "?", f->pc);
            return exec_fail_dbg(vm, __LINE__);
        }
        if (__builtin_expect(f->pc >= f->code_len, 0))
        {
            fprintf(stderr, "csgv: method fell off the end\n");
            return exec_fail_dbg(vm, __LINE__);
        }
        /* CSIT 即时编译 */
        if (csit_on)
        {
            MethodInfo *cm_ = (MethodInfo *)f->method;
            if (cm_ && cm_->csit_state == 1 && cm_->csit_meta)
            {
                csit_stat_enter();
                int cr_ = csit_try_enter(vm, f, preempt_on);
                if (cr_ == CSIT_RET_DONE)
                    return 0;
                if (cr_ == CSIT_RET_ERR)
                    return exec_fail_dbg(vm, __LINE__);
                if (cr_ == CSIT_RET_CONT)
                    continue;
                if (cr_ == CSIT_RET_RET)
                    continue; /* 机器码内联退帧：栈顶已回到调用者 */
                if (cr_ == CSIT_RET_DEOPT)
                    csit_stat_deopt();
                /* DEOPT：f->pc/f->sp 已精确写回，落到下方解释器执行当前指令 */
            }
            else if (cm_ && cm_->csit_state == 0)
            {
                if (++cm_->csit_hits >= csit_threshold() && f->owner &&
                    &f->owner->cf == f->clazz)
                {
                    csit_compile_method(vm, f->owner, cm_);
                }
            }
        }
        /* 快速内循环 */
        int qtyped = 0;
        if (__builtin_expect(!any_slow_hook && !s_no_typed, 1) && f->method && f->owner &&
            &f->owner->cf == f->clazz)
        {
            MethodInfo *qm_ = (MethodInfo *)f->method;
            int8_t vs = qm_->verify_state;
            if (__builtin_expect(vs == 0, 0))
                vs = vm_verify_ensure(f->owner, qm_) ? 1 : -1;
            qtyped = vs > 0 && f->locals_cap >= qm_->max_locals &&
                     f->stack_cap >= qm_->max_stack;
        }
        if (__builtin_expect(!any_slow_hook, 1))
        {
            static void *s_qtab[256];
            static void *s_qtab_t[256];
            if (__builtin_expect(!s_qtab[0], 0))
            {
                for (int qi = 0; qi < 256; qi++)
                    s_qtab[qi] = &&q_out;
                s_qtab[0x01] = &&q_aconst_null;
                for (int qi = 0x02; qi <= 0x08; qi++)
                    s_qtab[qi] = &&q_iconst;
                s_qtab[0x10] = &&q_bipush;
                s_qtab[0x11] = &&q_sipush;
                s_qtab[0x15] = &&q_load;
                s_qtab[0x19] = &&q_load;
                for (int qi = 0x1a; qi <= 0x1d; qi++)
                    s_qtab[qi] = &&q_iload_n;
                for (int qi = 0x2a; qi <= 0x2d; qi++)
                    s_qtab[qi] = &&q_aload_n;
                s_qtab[0x36] = &&q_store;
                s_qtab[0x3a] = &&q_store;
                for (int qi = 0x3b; qi <= 0x3e; qi++)
                    s_qtab[qi] = &&q_istore_n;
                for (int qi = 0x4b; qi <= 0x4e; qi++)
                    s_qtab[qi] = &&q_astore_n;
                s_qtab[0x57] = &&q_pop;
                s_qtab[0x59] = &&q_dup;
                s_qtab[0x60] = &&q_iadd;
                s_qtab[0x64] = &&q_isub;
                s_qtab[0x68] = &&q_imul;
                s_qtab[0x78] = &&q_ishl;
                s_qtab[0x7a] = &&q_ishr;
                s_qtab[0x7c] = &&q_iushr;
                s_qtab[0x7e] = &&q_iand;
                s_qtab[0x80] = &&q_ior;
                s_qtab[0x82] = &&q_ixor;
                s_qtab[0x84] = &&q_iinc;
                for (int qi = 0x99; qi <= 0x9e; qi++)
                    s_qtab[qi] = &&q_if;
                for (int qi = 0x9f; qi <= 0xa4; qi++)
                    s_qtab[qi] = &&q_if_icmp;
                s_qtab[0xa5] = &&q_if_acmp;
                s_qtab[0xa6] = &&q_if_acmp;
                s_qtab[0xa7] = &&q_goto;
                s_qtab[0xb4] = &&q_getfield;
                s_qtab[0xb5] = &&q_putfield;
                s_qtab[0xb2] = &&q_getstatic;
                s_qtab[0x32] = &&q_aaload;
                s_qtab[0x2e] = &&q_iaload;
                s_qtab[0x33] = &&q_iaload;
                s_qtab[0x34] = &&q_iaload;
                s_qtab[0x35] = &&q_iaload;
                s_qtab[0xc0] = &&q_checkcast;
                s_qtab[0xbe] = &&q_arraylength;
                s_qtab[0xc6] = &&q_ifnull;
                s_qtab[0xc7] = &&q_ifnull;
                memcpy(s_qtab_t, s_qtab, sizeof(s_qtab_t));
                s_qtab_t[0x57] = &&qt_pop;
                s_qtab_t[0x59] = &&qt_dup;
                s_qtab_t[0x60] = &&qt_iadd;
                s_qtab_t[0x64] = &&qt_isub;
                s_qtab_t[0x68] = &&qt_imul;
                s_qtab_t[0x78] = &&qt_ishl;
                s_qtab_t[0x7a] = &&qt_ishr;
                s_qtab_t[0x7c] = &&qt_iushr;
                s_qtab_t[0x7e] = &&qt_iand;
                s_qtab_t[0x80] = &&qt_ior;
                s_qtab_t[0x82] = &&qt_ixor;
                s_qtab_t[0x84] = &&qt_iinc;
                for (int qi = 0x99; qi <= 0x9e; qi++)
                    s_qtab_t[qi] = &&qt_if;
                for (int qi = 0x9f; qi <= 0xa4; qi++)
                    s_qtab_t[qi] = &&qt_if_icmp;
                s_qtab_t[0xc6] = &&qt_ifnull;
                s_qtab_t[0xc7] = &&qt_ifnull;
            }
            void *const *qtab = qtyped ? s_qtab_t : s_qtab;
            const uint8_t *qc = f->code;
            const uint32_t qlen = f->code_len;
            Value *qs = f->stack;
            Value *ql = f->locals;
            const int qcap = f->stack_cap;
            const unsigned qlcap = (unsigned)f->locals_cap;
            LoadedClass *qown = (f->owner && f->clazz && &f->owner->cf == f->clazz && vm->loader) ? f->owner : NULL;
            int sp = f->sp;
            uint32_t pc = f->pc;
            uint8_t qop;
            int16_t qoff;
#define Q_NEXT()                             \
    do                                       \
    {                                        \
        if (__builtin_expect(pc >= qlen, 0)) \
            goto q_out;                      \
        qop = qc[pc];                        \
        goto *qtab[qop];                     \
    } while (0)
            /* 条件跳转：目标越界时不改任何状态退回 switch 报错；向后跳转回循环头 */
#define Q_BRANCH(cond, npop)                      \
    do                                            \
    {                                             \
        if (pc + 3 > qlen)                        \
            goto q_out;                           \
        qoff = (int16_t)vm_u2(qc + pc + 1);       \
        if (cond)                                 \
        {                                         \
            int32_t _qt = (int32_t)pc + qoff;     \
            if (_qt < 0 || (uint32_t)_qt >= qlen) \
                goto q_out;                       \
            sp -= (npop);                         \
            pc = (uint32_t)_qt;                   \
            if (qoff <= 0)                        \
                goto q_flush;                     \
        }                                         \
        else                                      \
        {                                         \
            sp -= (npop);                         \
            pc += 3;                              \
        }                                         \
        Q_NEXT();                                 \
    } while (0)
#define Q_IBIN(expr)                                                            \
    do                                                                          \
    {                                                                           \
        if (sp < 2 || qs[sp - 1].kind != VAL_INT || qs[sp - 2].kind != VAL_INT) \
            goto q_out;                                                         \
        int32_t a = qs[sp - 2].data, b = qs[sp - 1].data;                       \
        (void)a;                                                                \
        (void)b;                                                                \
        qs[sp - 2] = v_int((int32_t)(expr));                                    \
        sp--;                                                                   \
        pc++;                                                                   \
        Q_NEXT();                                                               \
    } while (0)
            Q_NEXT();
        q_aconst_null:
            if (sp >= qcap)
                goto q_out;
            qs[sp++] = v_null();
            pc++;
            Q_NEXT();
        q_iconst:
            if (sp >= qcap)
                goto q_out;
            qs[sp++] = v_int((int32_t)qop - 0x03);
            pc++;
            Q_NEXT();
        q_bipush:
            if (sp >= qcap || pc + 2 > qlen)
                goto q_out;
            qs[sp++] = v_int((int8_t)qc[pc + 1]);
            pc += 2;
            Q_NEXT();
        q_sipush:
            if (sp >= qcap || pc + 3 > qlen)
                goto q_out;
            qs[sp++] = v_int((int16_t)vm_u2(qc + pc + 1));
            pc += 3;
            Q_NEXT();
        q_load:
            {
                if (sp >= qcap || pc + 2 > qlen)
                    goto q_out;
                unsigned ix = qc[pc + 1];
                if (ix >= qlcap)
                    goto q_out;
                qs[sp++] = ql[ix];
                pc += 2;
                Q_NEXT();
            }
        q_iload_n:
            {
                unsigned ix = (unsigned)qop - 0x1a;
                if (sp >= qcap || ix >= qlcap)
                    goto q_out;
                qs[sp++] = ql[ix];
                pc++;
                Q_NEXT();
            }
        q_aload_n:
            {
                unsigned ix = (unsigned)qop - 0x2a;
                if (sp >= qcap || ix >= qlcap)
                    goto q_out;
                qs[sp++] = ql[ix];
                pc++;
                Q_NEXT();
            }
        q_store:
            {
                if (sp < 1 || pc + 2 > qlen)
                    goto q_out;
                unsigned ix = qc[pc + 1];
                if (ix >= qlcap)
                    goto q_out;
                ql[ix] = qs[--sp];
                pc += 2;
                Q_NEXT();
            }
        q_istore_n:
            {
                unsigned ix = (unsigned)qop - 0x3b;
                if (sp < 1 || ix >= qlcap)
                    goto q_out;
                ql[ix] = qs[--sp];
                pc++;
                Q_NEXT();
            }
        q_astore_n:
            {
                unsigned ix = (unsigned)qop - 0x4b;
                if (sp < 1 || ix >= qlcap)
                    goto q_out;
                ql[ix] = qs[--sp];
                pc++;
                Q_NEXT();
            }
        q_pop:
            if (sp < 1)
                goto q_out;
            sp--;
            pc++;
            Q_NEXT();
        q_dup:
            if (sp < 1 || sp >= qcap)
                goto q_out;
            qs[sp] = qs[sp - 1];
            sp++;
            pc++;
            Q_NEXT();
        q_iadd:
            Q_IBIN((uint32_t)a + (uint32_t)b);
        q_isub:
            Q_IBIN((uint32_t)a - (uint32_t)b);
        q_imul:
            Q_IBIN((uint32_t)a * (uint32_t)b);
        q_ishl:
            Q_IBIN((uint32_t)a << (b & 0x1f));
        q_ishr:
            Q_IBIN(a >> (b & 0x1f));
        q_iushr:
            Q_IBIN((uint32_t)a >> (b & 0x1f));
        q_iand:
            Q_IBIN(a & b);
        q_ior:
            Q_IBIN(a | b);
        q_ixor:
            Q_IBIN(a ^ b);
        q_iinc:
            {
                if (pc + 3 > qlen)
                    goto q_out;
                unsigned ix = qc[pc + 1];
                if (ix >= qlcap || ql[ix].kind != VAL_INT)
                    goto q_out;
                ql[ix] = v_int((int32_t)((uint32_t)ql[ix].data + (uint32_t)(int32_t)(int8_t)qc[pc + 2]));
                pc += 3;
                Q_NEXT();
            }
        q_if:
            {
                if (sp < 1 || qs[sp - 1].kind != VAL_INT)
                    goto q_out;
                int32_t a = qs[sp - 1].data;
                int c;
                switch (qop)
                {
                case 0x99:
                    c = a == 0;
                    break;
                case 0x9a:
                    c = a != 0;
                    break;
                case 0x9b:
                    c = a < 0;
                    break;
                case 0x9c:
                    c = a >= 0;
                    break;
                case 0x9d:
                    c = a > 0;
                    break;
                default:
                    c = a <= 0;
                    break;
                }
                Q_BRANCH(c, 1);
            }
        q_if_icmp:
            {
                if (sp < 2 || qs[sp - 1].kind != VAL_INT || qs[sp - 2].kind != VAL_INT)
                    goto q_out;
                int32_t a = qs[sp - 2].data, b = qs[sp - 1].data;
                int c;
                switch (qop)
                {
                case 0x9f:
                    c = a == b;
                    break;
                case 0xa0:
                    c = a != b;
                    break;
                case 0xa1:
                    c = a < b;
                    break;
                case 0xa2:
                    c = a >= b;
                    break;
                case 0xa3:
                    c = a > b;
                    break;
                default:
                    c = a <= b;
                    break;
                }
                Q_BRANCH(c, 2);
            }
        q_if_acmp:
            {
                if (sp < 2)
                    goto q_out;
                const Value *av = &qs[sp - 2], *bv = &qs[sp - 1];
                int same = (av->kind == VAL_NULL && bv->kind == VAL_NULL) ||
                           (av->kind == VAL_REF && bv->kind == VAL_REF && av->data == bv->data);
                Q_BRANCH(qop == 0xa5 ? same : !same, 2);
            }
        q_ifnull:
            {
                if (sp < 1)
                    goto q_out;
                int is_null = qs[sp - 1].kind == VAL_NULL;
                Q_BRANCH(qop == 0xc6 ? is_null : !is_null, 1);
            }
        q_goto:
            Q_BRANCH(1, 0);
        q_getfield:
            {
                if (!qown || sp < 1 || pc + 3 > qlen || qs[sp - 1].kind != VAL_REF)
                    goto q_out;
                CpFieldRes *fr = cp_field_slot(qown, vm_u2(qc + pc + 1));
                if (!fr || fr->state != 1 || fr->is_static)
                    goto q_out;
                Obj *io = heap_get(vm, qs[sp - 1].data);
                if (!io || !io->slots || fr->slot < 0 || fr->slot >= io->slot_count)
                    goto q_out;
                Value sv = inst_slot_load(io, fr->slot);
                switch (sv.kind)
                {
                case VAL_INT:
                    qs[sp - 1] = v_int(sv.data);
                    break;
                case VAL_REF:
                    qs[sp - 1] = v_ref(sv.data);
                    break;
                case VAL_FLOAT:
                    qs[sp - 1] = v_float(sv.fdata);
                    break;
                case VAL_LONG:
                case VAL_DOUBLE:
                    goto q_out;
                default:
                    qs[sp - 1] = v_null();
                    break;
                }
                pc += 3;
                Q_NEXT();
            }
        q_putfield:
            {
                if (!qown || sp < 2 || pc + 3 > qlen || qs[sp - 2].kind != VAL_REF)
                    goto q_out;
                CpFieldRes *fr = cp_field_slot(qown, vm_u2(qc + pc + 1));
                if (!fr || fr->state != 1 || fr->is_static || fr->kind == 'J' || fr->kind == 'D')
                    goto q_out;
                Obj *io = heap_get(vm, qs[sp - 2].data);
                if (!io || !io->slots || fr->slot < 0 || fr->slot >= io->slot_count)
                    goto q_out;
                inst_slot_store(io, fr->slot, &qs[sp - 1]);
                sp -= 2;
                pc += 3;
                Q_NEXT();
            }
        q_getstatic:
            {
                if (!qown || sp >= qcap || pc + 3 > qlen)
                    goto q_out;
                CpFieldRes *fr = cp_field_slot(qown, vm_u2(qc + pc + 1));
                if (!fr || fr->state != 1 || !fr->is_static || !fr->decl ||
                    fr->decl->init_state != CL_INIT_DONE || !fr->decl->statics)
                    goto q_out;
                const ClValue *sv = &fr->decl->statics[fr->slot];
                switch (sv->kind)
                {
                case VAL_INT:
                    qs[sp++] = v_int(sv->data);
                    break;
                case VAL_REF:
                    qs[sp++] = v_ref(sv->data);
                    break;
                case VAL_FLOAT:
                    qs[sp++] = v_float(sv->fdata);
                    break;
                case VAL_LONG:
                case VAL_DOUBLE:
                    goto q_out;
                default:
                    qs[sp++] = v_null();
                    break;
                }
                pc += 3;
                Q_NEXT();
            }
        q_aaload:
            {
                if (sp < 2 || qs[sp - 1].kind != VAL_INT || qs[sp - 2].kind != VAL_REF)
                    goto q_out;
                Obj *o = heap_get(vm, qs[sp - 2].data);
                int32_t ix = qs[sp - 1].data;
                if (!o || !obj_is_ref_array(o->kind) || !o->refs || ix < 0 || ix >= o->length)
                    goto q_out;
                int32_t h = o->refs[ix];
                qs[sp - 2] = h < 0 ? v_null() : v_ref(h);
                sp--;
                pc++;
                Q_NEXT();
            }
        q_iaload:
            {
                if (sp < 2 || qs[sp - 1].kind != VAL_INT || qs[sp - 2].kind != VAL_REF)
                    goto q_out;
                Obj *o = heap_get(vm, qs[sp - 2].data);
                int32_t ix = qs[sp - 1].data;
                ObjKind want = qop == 0x2e ? OBJ_INT_ARRAY : qop == 0x33 ? OBJ_BYTE_ARRAY
                                                         : qop == 0x34   ? OBJ_CHAR_ARRAY
                                                                         : OBJ_SHORT_ARRAY;
                if (!o || o->kind != want || !o->ints || ix < 0 || ix >= o->length)
                    goto q_out;
                int32_t x = o->ints[ix];
                if (qop == 0x33)
                    x = (int32_t)(int8_t)x;
                else if (qop == 0x34)
                    x = (int32_t)(uint16_t)x;
                else if (qop == 0x35)
                    x = (int32_t)(int16_t)x;
                qs[sp - 2] = v_int(x);
                sp--;
                pc++;
                Q_NEXT();
            }
        q_checkcast:
            {
                /* 只处理 null（常量池项已解析过）与单态 IC 命中且结果为真的情形 */
                if (!qown || sp < 1 || pc + 3 > qlen)
                    goto q_out;
                CpClassRes *cr = cp_class_slot(qown, vm_u2(qc + pc + 1));
                if (!cr || !cr->lc)
                    goto q_out;
                const Value *tv = &qs[sp - 1];
                if (tv->kind != VAL_NULL)
                {
                    if (tv->kind != VAL_REF || !cr->sub_ready || !cr->sub_result)
                        goto q_out;
                    Obj *o = heap_get(vm, tv->data);
                    if (!o || o->kind != OBJ_INSTANCE || !o->inst_class || cr->sub_recv != o->inst_class)
                        goto q_out;
                }
                pc += 3;
                Q_NEXT();
            }
        q_arraylength:
            {
                if (sp < 1 || qs[sp - 1].kind != VAL_REF)
                    goto q_out;
                Obj *o = heap_get(vm, qs[sp - 1].data);
                if (!o || (!obj_is_prim_array(o->kind) && !obj_is_ref_array(o->kind)))
                    goto q_out;
                qs[sp - 1] = v_int(o->length);
                pc++;
                Q_NEXT();
            }
            /* ===== StackMapTable 类型检查通过后的免检查快路径 ===== */
#define Q_BRANCH_FAST(cond, npop)                \
    do                                           \
    {                                            \
        qoff = (int16_t)vm_u2(qc + pc + 1);      \
        if (cond)                                \
        {                                        \
            sp -= (npop);                        \
            pc = (uint32_t)((int32_t)pc + qoff); \
            if (qoff <= 0)                       \
                goto q_flush;                    \
        }                                        \
        else                                     \
        {                                        \
            sp -= (npop);                        \
            pc += 3;                             \
        }                                        \
        Q_NEXT();                                \
    } while (0)
#define QT_IBIN(expr)                                     \
    do                                                    \
    {                                                     \
        int32_t a = qs[sp - 2].data, b = qs[sp - 1].data; \
        (void)a;                                          \
        (void)b;                                          \
        qs[sp - 2] = v_int((int32_t)(expr));              \
        sp--;                                             \
        pc++;                                             \
        Q_NEXT();                                         \
    } while (0)
        qt_pop:
            sp--;
            pc++;
            Q_NEXT();
        qt_dup:
            qs[sp] = qs[sp - 1];
            sp++;
            pc++;
            Q_NEXT();
        qt_iadd:
            QT_IBIN((uint32_t)a + (uint32_t)b);
        qt_isub:
            QT_IBIN((uint32_t)a - (uint32_t)b);
        qt_imul:
            QT_IBIN((uint32_t)a * (uint32_t)b);
        qt_ishl:
            QT_IBIN((uint32_t)a << (b & 0x1f));
        qt_ishr:
            QT_IBIN(a >> (b & 0x1f));
        qt_iushr:
            QT_IBIN((uint32_t)a >> (b & 0x1f));
        qt_iand:
            QT_IBIN(a & b);
        qt_ior:
            QT_IBIN(a | b);
        qt_ixor:
            QT_IBIN(a ^ b);
        qt_iinc:
            {
                unsigned ix = qc[pc + 1];
                ql[ix] = v_int((int32_t)((uint32_t)ql[ix].data + (uint32_t)(int32_t)(int8_t)qc[pc + 2]));
                pc += 3;
                Q_NEXT();
            }
        qt_if:
            {
                int32_t a = qs[sp - 1].data;
                int c;
                switch (qop)
                {
                case 0x99:
                    c = a == 0;
                    break;
                case 0x9a:
                    c = a != 0;
                    break;
                case 0x9b:
                    c = a < 0;
                    break;
                case 0x9c:
                    c = a >= 0;
                    break;
                case 0x9d:
                    c = a > 0;
                    break;
                default:
                    c = a <= 0;
                    break;
                }
                Q_BRANCH_FAST(c, 1);
            }
        qt_if_icmp:
            {
                int32_t a = qs[sp - 2].data, b = qs[sp - 1].data;
                int c;
                switch (qop)
                {
                case 0x9f:
                    c = a == b;
                    break;
                case 0xa0:
                    c = a != b;
                    break;
                case 0xa1:
                    c = a < b;
                    break;
                case 0xa2:
                    c = a >= b;
                    break;
                case 0xa3:
                    c = a > b;
                    break;
                default:
                    c = a <= b;
                    break;
                }
                Q_BRANCH_FAST(c, 2);
            }
        qt_ifnull:
            {
                int is_null = qs[sp - 1].kind == VAL_NULL;
                Q_BRANCH_FAST(qop == 0xc6 ? is_null : !is_null, 1);
            }
#undef Q_BRANCH_FAST
#undef QT_IBIN
#undef Q_NEXT
#undef Q_BRANCH
#undef Q_IBIN
        q_flush:
            f->sp = sp;
            f->pc = pc;
            continue;
        q_out:
            f->sp = sp;
            f->pc = pc;
            if (pc >= qlen)
                continue;
        }
        uint32_t at = f->pc;
        vm->cur_at = at;
        uint8_t op = f->code[f->pc++];
        if (__builtin_expect(any_slow_hook, 0))
        {
            if (g_sample)
            {
                static unsigned long long g_ops = 0;
                if ((g_ops++ & 0xFFULL) == 0 && f->method && f->clazz && f->owner)
                {
                    const char *sm = cf_utf8(f->clazz, f->method->name_index);
                    fprintf(stderr, "[sample %llu t=%.2f] %s.%s pc=%u op=0x%02x f=%d\n",
                            g_ops, (double)clock() / CLOCKS_PER_SEC, f->owner->name, sm ? sm : "?", at, op, vm->frame_count - 1);
                }
            }
            if (vm->trace)
            {
                const char *kind = "empty";
                if (f->sp > 0)
                {
                    uint8_t k = f->stack[f->sp - 1].kind;
                    kind = k == VAL_INT ? "int" : (k == VAL_REF ? "ref" : "null");
                }
                fprintf(stderr, "[%04u] op=0x%02x sp=%d top=%s frame=%d\n",
                        at, op, f->sp, kind, vm->frame_count - 1);
            }
        }

        switch (op)
        {
        case 0x00: /* nop */
            break;
        case 0x01: /* aconst_null */
            f->stack[f->sp++] = v_null();
            break;
        case 0x02: /* iconst_m1 */
            f->stack[f->sp++] = v_int(-1);
            break;
        case 0x03: /* iconst_0 */
        case 0x04: /* iconst_1 */
        case 0x05: /* iconst_2 */
        case 0x06: /* iconst_3 */
        case 0x07: /* iconst_4 */
        case 0x08: /* iconst_5 */
            f->stack[f->sp++] = v_int((int32_t)(op - 0x03));
            break;
        case 0x09: /* lconst_0 */
            if (push_long(f, 0) != 0)
                return exec_fail_dbg(vm, __LINE__);
            break;
        case 0x0a: /* lconst_1 */
            if (push_long(f, 1) != 0)
                return exec_fail_dbg(vm, __LINE__);
            break;
        case 0x0b: /* fconst_0 */
            f->stack[f->sp++] = v_float(0.0f);
            break;
        case 0x0c: /* fconst_1 */
            f->stack[f->sp++] = v_float(1.0f);
            break;
        case 0x0d: /* fconst_2 */
            f->stack[f->sp++] = v_float(2.0f);
            break;
        case 0x0e: /* dconst_0 */
            if (push_double(f, 0.0) != 0)
                return exec_fail_dbg(vm, __LINE__);
            break;
        case 0x0f: /* dconst_1 */
            if (push_double(f, 1.0) != 0)
                return exec_fail_dbg(vm, __LINE__);
            break;
        case 0x10: /* bipush */
            if (f->pc + 1 > f->code_len)
                return exec_fail_dbg(vm, __LINE__);
            f->stack[f->sp++] = v_int((int8_t)f->code[f->pc++]);
            break;
        case 0x11: /* sipush */
            if (f->pc + 2 > f->code_len)
                return exec_fail_dbg(vm, __LINE__);
            f->stack[f->sp++] = v_int((int16_t)vm_u2(f->code + f->pc));
            f->pc += 2;
            break;
        case 0x12: /* ldc：1 字节常量池下标 */
        case 0x13:
        { /* ldc_w：2 字节常量池下标 */
            uint16_t idx;
            if (op == 0x12)
            {
                if (f->pc + 1 > f->code_len)
                    return exec_fail_dbg(vm, __LINE__);
                idx = f->code[f->pc++];
            }
            else
            {
                if (f->pc + 2 > f->code_len)
                    return exec_fail_dbg(vm, __LINE__);
                idx = vm_u2(f->code + f->pc);
                f->pc += 2;
            }
            if (!f->clazz || push_ldc(vm, f, idx) != 0)
                return exec_fail_dbg(vm, __LINE__);
            break;
        }
        case 0x14:
        { /* ldc2_w：CONSTANT_Long / CONSTANT_Double */
            if (f->pc + 2 > f->code_len || !f->clazz)
                return exec_fail_dbg(vm, __LINE__);
            uint16_t idx = vm_u2(f->code + f->pc);
            f->pc += 2;
            if (idx == 0 || idx >= f->clazz->cp_count)
                return exec_fail_dbg(vm, __LINE__);
            CpEntry *e = &f->clazz->cp[idx];
            if (e->tag == 5)
            {
                int64_t lv = ((int64_t)(uint64_t)e->u.lval.hi << 32) |
                             (int64_t)(uint64_t)e->u.lval.lo;
                if (push_long(f, lv) != 0)
                    return exec_fail_dbg(vm, __LINE__);
            }
            else if (e->tag == 6)
            {
                uint64_t bits = ((uint64_t)e->u.lval.hi << 32) |
                                (uint64_t)e->u.lval.lo;
                double dv = 0.0;
                memcpy(&dv, &bits, sizeof(dv));
                if (push_double(f, dv) != 0)
                    return exec_fail_dbg(vm, __LINE__);
            }
            else
            {
                fprintf(stderr, "csgv: ldc2_w expects CONSTANT_Long/Double\n");
                return exec_fail_dbg(vm, __LINE__);
            }
            break;
        }
        case 0x15: /* iload */
        case 0x19:
        { /* aload */
            if (f->pc + 1 > f->code_len)
                return exec_fail_dbg(vm, __LINE__);
            uint16_t index = f->code[f->pc++];
            if (index >= f->locals_cap)
                return exec_fail_dbg(vm, __LINE__);
            f->stack[f->sp++] = f->locals[index];
            break;
        }
        case 0x16:
        { /* lload */
            if (f->pc + 1 > f->code_len)
                return exec_fail_dbg(vm, __LINE__);
            uint16_t index = f->code[f->pc++];
            if (load_long_local(f, (int)index) != 0)
                return exec_fail_dbg(vm, __LINE__);
            break;
        }
        case 0x17:
        { /* fload */
            if (f->pc + 1 > f->code_len)
                return exec_fail_dbg(vm, __LINE__);
            uint16_t index = f->code[f->pc++];
            if (index >= f->locals_cap)
                return exec_fail_dbg(vm, __LINE__);
            if (f->locals[index].kind != VAL_FLOAT)
                return exec_fail_dbg(vm, __LINE__);
            f->stack[f->sp++] = f->locals[index];
            break;
        }
        case 0x18:
        { /* dload */
            if (f->pc + 1 > f->code_len)
                return exec_fail_dbg(vm, __LINE__);
            uint16_t index = f->code[f->pc++];
            if (load_double_local(f, (int)index) != 0)
                return exec_fail_dbg(vm, __LINE__);
            break;
        }
        case 0x1a: /* iload_0 */
        case 0x1b: /* iload_1 */
        case 0x1c: /* iload_2 */
        case 0x1d: /* iload_3 */
            f->stack[f->sp++] = f->locals[op - 0x1a];
            break;
        case 0x1e: /* lload_0 */
        case 0x1f: /* lload_1 */
        case 0x20: /* lload_2 */
        case 0x21: /* lload_3 */
            if (load_long_local(f, op - 0x1e) != 0)
                return exec_fail_dbg(vm, __LINE__);
            break;
        case 0x22: /* fload_0 */
        case 0x23: /* fload_1 */
        case 0x24: /* fload_2 */
        case 0x25:
        { /* fload_3 */
            int slot = op - 0x22;
            if (f->locals[slot].kind != VAL_FLOAT)
                return exec_fail_dbg(vm, __LINE__);
            f->stack[f->sp++] = f->locals[slot];
            break;
        }
        case 0x26: /* dload_0 */
        case 0x27: /* dload_1 */
        case 0x28: /* dload_2 */
        case 0x29: /* dload_3 */
            if (load_double_local(f, op - 0x26) != 0)
                return exec_fail_dbg(vm, __LINE__);
            break;
        case 0x2a: /* aload_0 */
        case 0x2b: /* aload_1 */
        case 0x2c: /* aload_2 */
        case 0x2d: /* aload_3 */
            f->stack[f->sp++] = f->locals[op - 0x2a];
            break;
        case 0x2e: /* iaload */
        case 0x2f: /* laload */
        case 0x30: /* faload */
        case 0x31: /* daload */
        case 0x33: /* baload */
        case 0x34: /* caload */
        case 0x35: /* saload */
        case 0x32:
        { /* aaload */
            if (f->sp < 2)
                return exec_fail_dbg(vm, __LINE__);
            Value iv = f->stack[--f->sp];
            Value av = f->stack[--f->sp];
            int32_t index;
            if (value_as_int(&iv, &index))
                return exec_fail_dbg(vm, __LINE__);
            if (av.kind == VAL_NULL)
            {
                if (vm->throw_exception(vm, vm->alloc_exception(vm, "java/lang/NullPointerException"), at) != 0)
                    return exec_fail_dbg(vm, __LINE__);
                break;
            }
            Obj *o = heap_get(vm, av.data);
            if (!o)
            {
                fprintf(stderr, "csgv: invalid reference value in aload\n");
                return exec_fail_dbg(vm, __LINE__);
            }
            if (op == 0x32)
            {
                if (!obj_is_ref_array(o->kind))
                {
                    fprintf(stderr, "csgv: array type mismatch in aaload\n");
                    return exec_fail_dbg(vm, __LINE__);
                }
            }
            else
            {
                ObjKind want = OBJ_INT_ARRAY;
                const char *what = "iaload";
                if (op == 0x2f)
                {
                    want = OBJ_LONG_ARRAY;
                    what = "laload";
                }
                else if (op == 0x30)
                {
                    want = OBJ_FLOAT_ARRAY;
                    what = "faload";
                }
                else if (op == 0x31)
                {
                    want = OBJ_DOUBLE_ARRAY;
                    what = "daload";
                }
                else if (op == 0x33)
                {
                    want = OBJ_BYTE_ARRAY;
                    what = "baload";
                }
                else if (op == 0x34)
                {
                    want = OBJ_CHAR_ARRAY;
                    what = "caload";
                }
                else if (op == 0x35)
                {
                    want = OBJ_SHORT_ARRAY;
                    what = "saload";
                }
                o = array_of(vm, &av, want, what);
                if (!o)
                    return exec_fail_dbg(vm, __LINE__);
            }
            if (index < 0 || index >= o->length)
            {
                if (vm->throw_exception(vm, vm->alloc_exception(vm, "java/lang/ArrayIndexOutOfBoundsException"), at) != 0)
                    return exec_fail_dbg(vm, __LINE__);
                break;
            }
            if (op == 0x32)
            {
                int32_t handle = o->refs[index];
                f->stack[f->sp++] = handle < 0 ? v_null() : v_ref(handle);
            }
            else if (op == 0x2f)
            {
                if (!o->longs)
                    return exec_fail_dbg(vm, __LINE__);
                if (push_long(f, o->longs[index]) != 0)
                    return exec_fail_dbg(vm, __LINE__);
            }
            else if (op == 0x30)
            {
                if (!o->floats)
                    return exec_fail_dbg(vm, __LINE__);
                f->stack[f->sp++] = v_float(o->floats[index]);
            }
            else if (op == 0x31)
            {
                if (!o->doubles)
                    return exec_fail_dbg(vm, __LINE__);
                if (push_double(f, o->doubles[index]) != 0)
                    return exec_fail_dbg(vm, __LINE__);
            }
            else
            {
                int32_t x = o->ints[index];
                if (op == 0x33)
                    x = (int32_t)(int8_t)x;
                else if (op == 0x34)
                    x = (int32_t)(uint16_t)x;
                else if (op == 0x35)
                    x = (int32_t)(int16_t)x;
                f->stack[f->sp++] = v_int(x);
            }
            break;
        }
        case 0x36: /* istore */
        case 0x3a:
        { /* astore */
            if (f->pc + 1 > f->code_len)
                return exec_fail_dbg(vm, __LINE__);
            uint16_t index = f->code[f->pc++];
            if (index >= f->locals_cap || f->sp < 1)
            {
                fprintf(stderr, "csgv: astore fail idx=%u locals_cap=%d sp=%d pc=%u\n",
                        (unsigned)index, f->locals_cap, f->sp, f->pc - 1);
                return exec_fail_dbg(vm, __LINE__);
            }
            f->locals[index] = f->stack[--f->sp];
            break;
        }
        case 0x37:
        { /* lstore */
            if (f->pc + 1 > f->code_len)
                return exec_fail_dbg(vm, __LINE__);
            uint16_t index = f->code[f->pc++];
            int64_t lv;
            if (pop_long(f, &lv) != 0)
                return exec_fail_dbg(vm, __LINE__);
            if (store_long_local(f, (int)index, lv) != 0)
                return exec_fail_dbg(vm, __LINE__);
            break;
        }
        case 0x38:
        { /* fstore */
            if (f->pc + 1 > f->code_len || f->sp < 1)
                return exec_fail_dbg(vm, __LINE__);
            uint16_t index = f->code[f->pc++];
            if (index >= f->locals_cap)
                return exec_fail_dbg(vm, __LINE__);
            Value v = f->stack[--f->sp];
            if (v.kind != VAL_FLOAT)
                return exec_fail_dbg(vm, __LINE__);
            f->locals[index] = v;
            break;
        }
        case 0x39:
        { /* dstore */
            if (f->pc + 1 > f->code_len)
                return exec_fail_dbg(vm, __LINE__);
            uint16_t index = f->code[f->pc++];
            double dv;
            if (pop_double(f, &dv) != 0)
                return exec_fail_dbg(vm, __LINE__);
            if (store_double_local(f, (int)index, dv) != 0)
                return exec_fail_dbg(vm, __LINE__);
            break;
        }
        case 0x3b: /* istore_0 */
        case 0x3c: /* istore_1 */
        case 0x3d: /* istore_2 */
        case 0x3e: /* istore_3 */
            f->locals[op - 0x3b] = f->stack[--f->sp];
            break;
        case 0x3f: /* lstore_0 */
        case 0x40: /* lstore_1 */
        case 0x41: /* lstore_2 */
        case 0x42:
        { /* lstore_3 */
            int64_t lv;
            if (pop_long(f, &lv) != 0)
                return exec_fail_dbg(vm, __LINE__);
            if (store_long_local(f, op - 0x3f, lv) != 0)
                return exec_fail_dbg(vm, __LINE__);
            break;
        }
        case 0x43: /* fstore_0 */
        case 0x44: /* fstore_1 */
        case 0x45: /* fstore_2 */
        case 0x46:
        { /* fstore_3 */
            if (f->sp < 1)
                return exec_fail_dbg(vm, __LINE__);
            Value v = f->stack[--f->sp];
            if (v.kind != VAL_FLOAT)
                return exec_fail_dbg(vm, __LINE__);
            f->locals[op - 0x43] = v;
            break;
        }
        case 0x47: /* dstore_0 */
        case 0x48: /* dstore_1 */
        case 0x49: /* dstore_2 */
        case 0x4a:
        { /* dstore_3 */
            double dv;
            if (pop_double(f, &dv) != 0)
                return exec_fail_dbg(vm, __LINE__);
            if (store_double_local(f, op - 0x47, dv) != 0)
                return exec_fail_dbg(vm, __LINE__);
            break;
        }
        case 0x4b: /* astore_0 */
        case 0x4c: /* astore_1 */
        case 0x4d: /* astore_2 */
        case 0x4e: /* astore_3 */
            f->locals[op - 0x4b] = f->stack[--f->sp];
            break;
        case 0xc4:
        { /* wide：2 字节局部变量下标（iinc 另带 2 字节有符号增量） */
            if (f->pc >= f->code_len)
                return exec_fail_dbg(vm, __LINE__);
            uint8_t wop = f->code[f->pc++];
            if (wop == 0x84)
            {
                if (f->pc + 4 > f->code_len)
                    return exec_fail_dbg(vm, __LINE__);
                uint16_t index = (uint16_t)(((uint16_t)f->code[f->pc] << 8) | f->code[f->pc + 1]);
                f->pc += 2;
                int16_t delta = (int16_t)(((uint16_t)f->code[f->pc] << 8) | f->code[f->pc + 1]);
                f->pc += 2;
                if (index >= f->locals_cap)
                    return exec_fail_dbg(vm, __LINE__);
                int32_t cur;
                if (value_as_int(&f->locals[index], &cur))
                    return exec_fail_dbg(vm, __LINE__);
                f->locals[index] = v_int(cur + delta);
                break;
            }
            if (f->pc + 2 > f->code_len)
                return exec_fail_dbg(vm, __LINE__);
            uint16_t index = (uint16_t)(((uint16_t)f->code[f->pc] << 8) | f->code[f->pc + 1]);
            f->pc += 2;
            if (wop == 0x15 || wop == 0x17 || wop == 0x19)
            {
                if (index >= f->locals_cap || f->sp >= f->stack_cap)
                    return exec_fail_dbg(vm, __LINE__);
                if (wop == 0x17 && f->locals[index].kind != VAL_FLOAT)
                    return exec_fail_dbg(vm, __LINE__);
                f->stack[f->sp++] = f->locals[index];
                break;
            }
            if (wop == 0x16)
            {
                if (load_long_local(f, (int)index) != 0)
                    return exec_fail_dbg(vm, __LINE__);
                break;
            }
            if (wop == 0x18)
            {
                if (load_double_local(f, (int)index) != 0)
                    return exec_fail_dbg(vm, __LINE__);
                break;
            }
            if (wop == 0x36 || wop == 0x38 || wop == 0x3a)
            {
                if (index >= f->locals_cap || f->sp < 1)
                    return exec_fail_dbg(vm, __LINE__);
                Value v = f->stack[--f->sp];
                if (wop == 0x38 && v.kind != VAL_FLOAT)
                    return exec_fail_dbg(vm, __LINE__);
                f->locals[index] = v;
                break;
            }
            if (wop == 0x37)
            {
                int64_t lv;
                if (pop_long(f, &lv) != 0)
                    return exec_fail_dbg(vm, __LINE__);
                if (store_long_local(f, (int)index, lv) != 0)
                    return exec_fail_dbg(vm, __LINE__);
                break;
            }
            if (wop == 0x39)
            {
                double dv;
                if (pop_double(f, &dv) != 0)
                    return exec_fail_dbg(vm, __LINE__);
                if (store_double_local(f, (int)index, dv) != 0)
                    return exec_fail_dbg(vm, __LINE__);
                break;
            }
            fprintf(stderr, "csgv: unsupported wide opcode 0x%02x at %u\n", wop, at);
            return exec_fail_dbg(vm, __LINE__);
        }
        case 0x84:
        { /* iinc：局部变量加常量，javac 用它实现 i++ */
            if (f->pc + 2 > f->code_len)
                return exec_fail_dbg(vm, __LINE__);
            uint16_t index = f->code[f->pc++];
            int8_t delta = (int8_t)f->code[f->pc++];
            if (index >= f->locals_cap)
                return exec_fail_dbg(vm, __LINE__);
            int32_t cur;
            if (value_as_int(&f->locals[index], &cur))
                return exec_fail_dbg(vm, __LINE__);
            f->locals[index] = v_int(cur + delta);
            break;
        }
        case 0x4f: /* iastore */
        case 0x50: /* lastore */
        case 0x51: /* fastore */
        case 0x52: /* dastore */
        case 0x54: /* bastore */
        case 0x55: /* castore */
        case 0x56: /* sastore */
        case 0x53:
        { /* aastore */
            int64_t lval = 0;
            float fval = 0.0f;
            double dval = 0.0;
            Value val;
            memset(&val, 0, sizeof(val));
            if (op == 0x50)
            {
                if (pop_long(f, &lval) != 0)
                    return exec_fail_dbg(vm, __LINE__);
            }
            else if (op == 0x51)
            {
                if (f->sp < 1)
                    return exec_fail_dbg(vm, __LINE__);
                if (value_as_float(&f->stack[--f->sp], &fval))
                    return exec_fail_dbg(vm, __LINE__);
            }
            else if (op == 0x52)
            {
                if (pop_double(f, &dval) != 0)
                    return exec_fail_dbg(vm, __LINE__);
            }
            else
            {
                if (f->sp < 1)
                    return exec_fail_dbg(vm, __LINE__);
                val = f->stack[--f->sp];
            }
            if (f->sp < 2)
                return exec_fail_dbg(vm, __LINE__);
            Value iv = f->stack[--f->sp];
            Value av = f->stack[--f->sp];
            int32_t index;
            if (value_as_int(&iv, &index))
                return exec_fail_dbg(vm, __LINE__);
            if (av.kind == VAL_NULL)
            {
                if (vm->throw_exception(vm, vm->alloc_exception(vm, "java/lang/NullPointerException"), at) != 0)
                    return exec_fail_dbg(vm, __LINE__);
                break;
            }
            Obj *o = heap_get(vm, av.data);
            if (!o)
            {
                fprintf(stderr, "csgv: invalid reference value in astore\n");
                return exec_fail_dbg(vm, __LINE__);
            }
            if (op == 0x53)
            {
                if (!obj_is_ref_array(o->kind))
                {
                    fprintf(stderr, "csgv: array type mismatch in aastore\n");
                    return exec_fail_dbg(vm, __LINE__);
                }
            }
            else
            {
                ObjKind want = OBJ_INT_ARRAY;
                const char *what = "iastore";
                if (op == 0x50)
                {
                    want = OBJ_LONG_ARRAY;
                    what = "lastore";
                }
                else if (op == 0x51)
                {
                    want = OBJ_FLOAT_ARRAY;
                    what = "fastore";
                }
                else if (op == 0x52)
                {
                    want = OBJ_DOUBLE_ARRAY;
                    what = "dastore";
                }
                else if (op == 0x54)
                {
                    want = OBJ_BYTE_ARRAY;
                    what = "bastore";
                }
                else if (op == 0x55)
                {
                    want = OBJ_CHAR_ARRAY;
                    what = "castore";
                }
                else if (op == 0x56)
                {
                    want = OBJ_SHORT_ARRAY;
                    what = "sastore";
                }
                o = array_of(vm, &av, want, what);
                if (!o)
                    return exec_fail_dbg(vm, __LINE__);
            }
            if (index < 0 || index >= o->length)
            {
                if (vm->throw_exception(vm, vm->alloc_exception(vm, "java/lang/ArrayIndexOutOfBoundsException"), at) != 0)
                    return exec_fail_dbg(vm, __LINE__);
                break;
            }
            if (op == 0x53)
            {
                if (val.kind == VAL_NULL)
                {
                    o->refs[index] = -1;
                }
                else
                {
                    Obj *so = heap_get(vm, val.data);
                    if (!so)
                    {
                        fprintf(stderr, "csgv: aastore bad element\n");
                        return exec_fail_dbg(vm, __LINE__);
                    }
                    if (o->kind == OBJ_STRING_ARRAY)
                    {
                        if (!string_is_object(so))
                        {
                            if (vm->throw_exception(vm, vm->alloc_exception(vm, "java/lang/ArrayStoreException"), at) != 0)
                                return exec_fail_dbg(vm, __LINE__);
                            break;
                        }
                    }
                    else if (o->kind == OBJ_REF_ARRAY)
                    {
                        if (o->elem_cls)
                        {
                            char want[256];
                            if (o->elem_cls[0] == '[')
                                snprintf(want, sizeof(want), "%s", o->elem_cls);
                            else if (o->elem_kind == OBJ_REF_ARRAY)
                                snprintf(want, sizeof(want), "[L%s;", o->elem_cls);
                            else
                                snprintf(want, sizeof(want), "%s", o->elem_cls);
                            if (!value_instanceof(vm, &val, want))
                            {
                                if (vm->throw_exception(vm, vm->alloc_exception(vm, "java/lang/ArrayStoreException"), at) != 0)
                                    return exec_fail_dbg(vm, __LINE__);
                                break;
                            }
                        }
                        else if (so->kind != o->elem_kind)
                        {
                            if (vm->throw_exception(vm, vm->alloc_exception(vm, "java/lang/ArrayStoreException"), at) != 0)
                                return exec_fail_dbg(vm, __LINE__);
                            break;
                        }
                    }
                    o->refs[index] = val.data;
                }
            }
            else if (op == 0x50)
            {
                if (!o->longs)
                    return exec_fail_dbg(vm, __LINE__);
                o->longs[index] = lval;
            }
            else if (op == 0x51)
            {
                if (!o->floats)
                    return exec_fail_dbg(vm, __LINE__);
                o->floats[index] = fval;
            }
            else if (op == 0x52)
            {
                if (!o->doubles)
                    return exec_fail_dbg(vm, __LINE__);
                o->doubles[index] = dval;
            }
            else
            {
                int32_t x;
                if (value_as_int(&val, &x))
                    return exec_fail_dbg(vm, __LINE__);
                if (op == 0x54)
                    x = (int32_t)(int8_t)x;
                else if (op == 0x55)
                    x = (int32_t)(uint16_t)x;
                else if (op == 0x56)
                    x = (int32_t)(int16_t)x;
                o->ints[index] = x;
            }
            break;
        }
        case 0x60: /* iadd */
        case 0x64: /* isub */
        case 0x68: /* imul */
        case 0x6c: /* idiv */
        case 0x70: /* irem */
        case 0x78: /* ishl */
        case 0x7a: /* ishr */
        case 0x7c: /* iushr */
        case 0x7e: /* iand */
        case 0x80: /* ior */
        case 0x82: /* ixor */
            if (binary_int(vm, f, op, at) != 0)
                return exec_fail_dbg(vm, __LINE__);
            break;
        case 0x61: /* ladd */
        case 0x65: /* lsub */
        case 0x69: /* lmul */
        case 0x6d: /* ldiv */
        case 0x71: /* lrem */
        case 0x7f: /* land */
        case 0x81: /* lor */
        case 0x83:
        { /* lxor */
            int64_t b, a;
            if (pop_long(f, &b) != 0 || pop_long(f, &a) != 0)
                return exec_fail_dbg(vm, __LINE__);
            int64_t r = 0;
            if (op == 0x61)
                r = a + b;
            else if (op == 0x65)
                r = a - b;
            else if (op == 0x69)
                r = a * b;
            else if (op == 0x6d || op == 0x71)
            {
                if (b == 0)
                {
                    if (vm->throw_exception(vm, vm->alloc_exception(vm, "java/lang/ArithmeticException"), at) != 0)
                        return exec_fail_dbg(vm, __LINE__);
                    break;
                }
                /* LONG_MIN / -1 按 JVM 规则保持 LONG_MIN；% 为 0 */
                if (a == INT64_MIN && b == -1)
                {
                    r = (op == 0x6d) ? a : 0;
                }
                else
                {
                    r = (op == 0x6d) ? (a / b) : (a % b);
                }
            }
            else if (op == 0x7f)
                r = a & b;
            else if (op == 0x81)
                r = a | b;
            else
                r = a ^ b;
            if (push_long(f, r) != 0)
                return exec_fail_dbg(vm, __LINE__);
            break;
        }
        case 0x79: /* lshl */
        case 0x7b: /* lshr */
        case 0x7d:
        { /* lushr */
            if (f->sp < 1)
                return exec_fail_dbg(vm, __LINE__);
            int32_t dist;
            if (value_as_int(&f->stack[--f->sp], &dist))
                return exec_fail_dbg(vm, __LINE__);
            int64_t a;
            if (pop_long(f, &a) != 0)
                return exec_fail_dbg(vm, __LINE__);
            unsigned s = (unsigned)dist & 63u;
            int64_t r;
            if (op == 0x79)
                r = (int64_t)((uint64_t)a << s);
            else if (op == 0x7b)
                r = a >> s;
            else
                r = (int64_t)((uint64_t)a >> s);
            if (push_long(f, r) != 0)
                return exec_fail_dbg(vm, __LINE__);
            break;
        }
        case 0x74:
        { /* ineg */
            if (f->sp < 1)
                return exec_fail_dbg(vm, __LINE__);
            int32_t x;
            if (value_as_int(&f->stack[f->sp - 1], &x))
                return exec_fail_dbg(vm, __LINE__);
            f->stack[f->sp - 1] = v_int((int32_t)(0u - (uint32_t)x));
            break;
        }
        case 0x75:
        { /* lneg */
            int64_t x;
            if (pop_long(f, &x) != 0)
                return exec_fail_dbg(vm, __LINE__);
            if (push_long(f, (int64_t)(0ull - (uint64_t)x)) != 0)
                return exec_fail_dbg(vm, __LINE__);
            break;
        }
        case 0x76:
        { /* fneg */
            if (f->sp < 1)
                return exec_fail_dbg(vm, __LINE__);
            float x;
            if (value_as_float(&f->stack[f->sp - 1], &x))
                return exec_fail_dbg(vm, __LINE__);
            f->stack[f->sp - 1] = v_float(-x);
            break;
        }
        case 0x77:
        { /* dneg */
            double x;
            if (pop_double(f, &x) != 0)
                return exec_fail_dbg(vm, __LINE__);
            if (push_double(f, -x) != 0)
                return exec_fail_dbg(vm, __LINE__);
            break;
        }
        case 0x62: /* fadd */
        case 0x66: /* fsub */
        case 0x6a: /* fmul */
        case 0x6e: /* fdiv */
        case 0x72:
        { /* frem */
            if (f->sp < 2)
                return exec_fail_dbg(vm, __LINE__);
            float b, a;
            if (value_as_float(&f->stack[f->sp - 1], &b))
                return exec_fail_dbg(vm, __LINE__);
            if (value_as_float(&f->stack[f->sp - 2], &a))
                return exec_fail_dbg(vm, __LINE__);
            f->sp -= 2;
            float r;
            if (op == 0x62)
                r = a + b;
            else if (op == 0x66)
                r = a - b;
            else if (op == 0x6a)
                r = a * b;
            else if (op == 0x6e)
                r = a / b;
            else
                r = fmodf(a, b);
            f->stack[f->sp++] = v_float(r);
            break;
        }
        case 0x63: /* dadd */
        case 0x67: /* dsub */
        case 0x6b: /* dmul */
        case 0x6f: /* ddiv */
        case 0x73:
        { /* drem */
            double b, a;
            if (pop_double(f, &b) != 0 || pop_double(f, &a) != 0)
                return exec_fail_dbg(vm, __LINE__);
            double r;
            if (op == 0x63)
                r = a + b;
            else if (op == 0x67)
                r = a - b;
            else if (op == 0x6b)
                r = a * b;
            else if (op == 0x6f)
                r = a / b;
            else
                r = fmod(a, b);
            if (push_double(f, r) != 0)
                return exec_fail_dbg(vm, __LINE__);
            break;
        }
        case 0x85:
        { /* i2l */
            if (f->sp < 1)
                return exec_fail_dbg(vm, __LINE__);
            int32_t x;
            if (value_as_int(&f->stack[--f->sp], &x))
                return exec_fail_dbg(vm, __LINE__);
            if (push_long(f, (int64_t)x) != 0)
                return exec_fail_dbg(vm, __LINE__);
            break;
        }
        case 0x86:
        { /* i2f */
            if (f->sp < 1)
                return exec_fail_dbg(vm, __LINE__);
            int32_t x;
            if (value_as_int(&f->stack[--f->sp], &x))
                return exec_fail_dbg(vm, __LINE__);
            f->stack[f->sp++] = v_float((float)x);
            break;
        }
        case 0x87:
        { /* i2d */
            if (f->sp < 1)
                return exec_fail_dbg(vm, __LINE__);
            int32_t x;
            if (value_as_int(&f->stack[--f->sp], &x))
                return exec_fail_dbg(vm, __LINE__);
            if (push_double(f, (double)x) != 0)
                return exec_fail_dbg(vm, __LINE__);
            break;
        }
        case 0x88:
        { /* l2i */
            int64_t x;
            if (pop_long(f, &x) != 0)
                return exec_fail_dbg(vm, __LINE__);
            f->stack[f->sp++] = v_int((int32_t)x);
            break;
        }
        case 0x89:
        { /* l2f */
            int64_t x;
            if (pop_long(f, &x) != 0)
                return exec_fail_dbg(vm, __LINE__);
            f->stack[f->sp++] = v_float((float)x);
            break;
        }
        case 0x8a:
        { /* l2d */
            int64_t x;
            if (pop_long(f, &x) != 0)
                return exec_fail_dbg(vm, __LINE__);
            if (push_double(f, (double)x) != 0)
                return exec_fail_dbg(vm, __LINE__);
            break;
        }
        case 0x8b:
        { /* f2i */
            if (f->sp < 1)
                return exec_fail_dbg(vm, __LINE__);
            float x;
            if (value_as_float(&f->stack[--f->sp], &x))
                return exec_fail_dbg(vm, __LINE__);
            f->stack[f->sp++] = v_int((int32_t)x);
            break;
        }
        case 0x8c:
        { /* f2l */
            if (f->sp < 1)
                return exec_fail_dbg(vm, __LINE__);
            float x;
            if (value_as_float(&f->stack[--f->sp], &x))
                return exec_fail_dbg(vm, __LINE__);
            if (push_long(f, (int64_t)x) != 0)
                return exec_fail_dbg(vm, __LINE__);
            break;
        }
        case 0x8d:
        { /* f2d */
            if (f->sp < 1)
                return exec_fail_dbg(vm, __LINE__);
            float x;
            if (value_as_float(&f->stack[--f->sp], &x))
                return exec_fail_dbg(vm, __LINE__);
            if (push_double(f, (double)x) != 0)
                return exec_fail_dbg(vm, __LINE__);
            break;
        }
        case 0x8e:
        { /* d2i */
            double x;
            if (pop_double(f, &x) != 0)
                return exec_fail_dbg(vm, __LINE__);
            f->stack[f->sp++] = v_int((int32_t)x);
            break;
        }
        case 0x8f:
        { /* d2l */
            double x;
            if (pop_double(f, &x) != 0)
                return exec_fail_dbg(vm, __LINE__);
            if (push_long(f, (int64_t)x) != 0)
                return exec_fail_dbg(vm, __LINE__);
            break;
        }
        case 0x90:
        { /* d2f */
            double x;
            if (pop_double(f, &x) != 0)
                return exec_fail_dbg(vm, __LINE__);
            f->stack[f->sp++] = v_float((float)x);
            break;
        }
        case 0x91:
        { /* i2b */
            int32_t x;
            if (f->sp < 1 || value_as_int(&f->stack[--f->sp], &x) != 0)
                return exec_fail_dbg(vm, __LINE__);
            f->stack[f->sp++] = v_int((int32_t)(int8_t)x);
            break;
        }
        case 0x92:
        { /* i2c */
            int32_t x;
            if (f->sp < 1 || value_as_int(&f->stack[--f->sp], &x) != 0)
                return exec_fail_dbg(vm, __LINE__);
            f->stack[f->sp++] = v_int(x & 0xFFFF);
            break;
        }
        case 0x93:
        { /* i2s */
            int32_t x;
            if (f->sp < 1 || value_as_int(&f->stack[--f->sp], &x) != 0)
                return exec_fail_dbg(vm, __LINE__);
            f->stack[f->sp++] = v_int((int32_t)(int16_t)x);
            break;
        }
        case 0x94:
        { /* lcmp */
            int64_t b, a;
            if (pop_long(f, &b) != 0 || pop_long(f, &a) != 0)
                return exec_fail_dbg(vm, __LINE__);
            int32_t r = (a > b) ? 1 : ((a < b) ? -1 : 0);
            f->stack[f->sp++] = v_int(r);
            break;
        }
        case 0x95: /* fcmpl */
        case 0x96:
        { /* fcmpg */
            if (f->sp < 2)
                return exec_fail_dbg(vm, __LINE__);
            float b, a;
            if (value_as_float(&f->stack[f->sp - 1], &b))
                return exec_fail_dbg(vm, __LINE__);
            if (value_as_float(&f->stack[f->sp - 2], &a))
                return exec_fail_dbg(vm, __LINE__);
            f->sp -= 2;
            f->stack[f->sp++] = v_int(fcmp_result(a, b, op == 0x96));
            break;
        }
        case 0x97: /* dcmpl */
        case 0x98:
        { /* dcmpg */
            double b, a;
            if (pop_double(f, &b) != 0 || pop_double(f, &a) != 0)
                return exec_fail_dbg(vm, __LINE__);
            f->stack[f->sp++] = v_int(dcmp_result(a, b, op == 0x98));
            break;
        }
        case 0x99: /* ifeq */
        case 0x9a: /* ifne */
        case 0x9b: /* iflt */
        case 0x9c: /* ifge */
        case 0x9d: /* ifgt */
        case 0x9e:
        { /* ifle */
            if (f->pc + 2 > f->code_len)
                return exec_fail_dbg(vm, __LINE__);
            int16_t offset = (int16_t)vm_u2(f->code + f->pc);
            f->pc += 2;
            if (f->sp < 1)
                return exec_fail_dbg(vm, __LINE__);
            int32_t a;
            if (value_as_int(&f->stack[--f->sp], &a))
                return exec_fail_dbg(vm, __LINE__);
            if (branch_cond(op, a, 0))
            {
                int32_t target = (int32_t)at + offset;
                if (target < 0 || (uint32_t)target >= f->code_len)
                    return exec_fail_dbg(vm, __LINE__);
                f->pc = (uint32_t)target;
            }
            break;
        }
        case 0x9f: /* if_icmpeq */
        case 0xa0: /* if_icmpne */
        case 0xa1: /* if_icmplt */
        case 0xa2: /* if_icmpge */
        case 0xa3: /* if_icmpgt */
        case 0xa4:
        { /* if_icmple */
            if (f->pc + 2 > f->code_len)
                return exec_fail_dbg(vm, __LINE__);
            int16_t offset = (int16_t)vm_u2(f->code + f->pc);
            f->pc += 2;
            if (f->sp < 2)
                return exec_fail_dbg(vm, __LINE__);
            int32_t a, b;
            if (value_as_int(&f->stack[--f->sp], &b))
                return exec_fail_dbg(vm, __LINE__);
            if (value_as_int(&f->stack[--f->sp], &a))
                return exec_fail_dbg(vm, __LINE__);
            if (branch_cond(op, a, b))
            {
                int32_t target = (int32_t)at + offset;
                if (target < 0 || (uint32_t)target >= f->code_len)
                    return exec_fail_dbg(vm, __LINE__);
                f->pc = (uint32_t)target;
            }
            break;
        }
        case 0xa5: /* if_acmpeq */
        case 0xa6:
        { /* if_acmpne */
            if (f->pc + 2 > f->code_len)
                return exec_fail_dbg(vm, __LINE__);
            int16_t offset = (int16_t)vm_u2(f->code + f->pc);
            f->pc += 2;
            if (f->sp < 2)
                return exec_fail_dbg(vm, __LINE__);
            Value bv = f->stack[--f->sp];
            Value av = f->stack[--f->sp];
            int same = 0;
            if (av.kind == VAL_NULL && bv.kind == VAL_NULL)
            {
                same = 1;
            }
            else if (av.kind == VAL_REF && bv.kind == VAL_REF &&
                     av.data == bv.data)
            {
                same = 1;
            }
            if ((op == 0xa5 && same) || (op == 0xa6 && !same))
            {
                int32_t target = (int32_t)at + offset;
                if (target < 0 || (uint32_t)target >= f->code_len)
                    return exec_fail_dbg(vm, __LINE__);
                f->pc = (uint32_t)target;
            }
            break;
        }
        case 0xaa: /* tableswitch */
        case 0xab:
        { /* lookupswitch */
            if (f->sp < 1)
                return exec_fail_dbg(vm, __LINE__);
            int32_t key;
            if (value_as_int(&f->stack[--f->sp], &key))
                return exec_fail_dbg(vm, __LINE__);
            uint32_t sw_pc = at;
            uint32_t pad = (4 - ((sw_pc + 1) % 4)) % 4;
            if (f->pc + pad + 12 > f->code_len)
                return exec_fail_dbg(vm, __LINE__);
            const uint8_t *base = f->code + f->pc + pad;
            int32_t def = (int32_t)vm_u4(base);
            int32_t jump = def;
            if (op == 0xaa)
            {
                int32_t low = (int32_t)vm_u4(base + 4);
                int32_t high = (int32_t)vm_u4(base + 8);
                if (key >= low && key <= high)
                {
                    const uint8_t *tab = base + 12;
                    int32_t off =
                        (int32_t)vm_u4(tab + (size_t)(key - low) * 4);
                    jump = off;
                }
            }
            else
            {
                int32_t npairs = (int32_t)vm_u4(base + 4);
                const uint8_t *pairs = base + 8;
                int32_t lo = 0, hi = npairs - 1;
                int found = 0;
                while (lo <= hi)
                {
                    int32_t mid = lo + (hi - lo) / 2;
                    int32_t match = (int32_t)vm_u4(pairs + (size_t)mid * 8);
                    if (match == key)
                    {
                        jump = (int32_t)vm_u4(pairs + (size_t)mid * 8 + 4);
                        found = 1;
                        break;
                    }
                    if (match < key)
                        lo = mid + 1;
                    else
                        hi = mid - 1;
                }
                if (!found)
                    jump = def;
            }
            int32_t target = (int32_t)sw_pc + jump;
            if (target < 0 || (uint32_t)target >= f->code_len)
                return exec_fail_dbg(vm, __LINE__);
            f->pc = (uint32_t)target;
            break;
        }
        case 0xa7:
        { /* goto */
            if (f->pc + 2 > f->code_len)
                return exec_fail_dbg(vm, __LINE__);
            int16_t offset = (int16_t)vm_u2(f->code + f->pc);
            f->pc += 2;
            int32_t target = (int32_t)at + offset;
            if (target < 0 || (uint32_t)target >= f->code_len)
                return exec_fail_dbg(vm, __LINE__);
            f->pc = (uint32_t)target;
            break;
        }
        case 0xb1: /* return */
            if (vm->frame_count == 1)
            {
                frame_leave_sync(vm, f);
                return 0;
            }
            frame_pop(vm, f);
            break;
        case 0xb2:
        { /* getstatic */
            if (f->pc + 2 > f->code_len || !f->clazz || !vm->loader)
                return exec_fail_dbg(vm, __LINE__);
            uint16_t idx = vm_u2(f->code + f->pc);
            if (f->owner && &f->owner->cf == f->clazz)
            {
                CpFieldRes *_fr = cp_field_slot(f->owner, idx);
                if (_fr && _fr->state == 1 && _fr->is_static &&
                    _fr->decl && _fr->decl->init_state == CL_INIT_DONE &&
                    _fr->decl->statics)
                {
                    f->pc += 2;
                    ClValue *_sv = &_fr->decl->statics[_fr->slot];
                    if (push_clvalue(f, _sv) != 0)
                        return exec_fail_dbg(vm, __LINE__);
                    break;
                }
            }
            f->pc += 2;
            const char *name = ref_name(f->clazz, idx);
            const char *owner = f->clazz->ref_class_name(f->clazz, idx);
            if (!name || !owner)
            {
                fprintf(stderr, "csgv: bad getstatic constant\n");
                return exec_fail_dbg(vm, __LINE__);
            }
            if (strcmp(owner, "java/lang/System") == 0 &&
                (strcmp(name, "out") == 0 || strcmp(name, "err") == 0))
            {
                static Vm *ss_vm = NULL;
                static int ss_out = -1, ss_err = -1;
                if (ss_vm != vm)
                {
                    ss_vm = vm;
                    ss_out = ss_err = -1;
                }
                int want_err = (strcmp(name, "err") == 0);
                int ph = want_err ? ss_err : ss_out;
                if (ph < 0)
                {
                    ph = alloc_fake_instance(vm, "java/io/PrintStream");
                    if (ph < 0)
                        return exec_fail_dbg(vm, __LINE__);
                    if (want_err)
                    {
                        LoadedClass *lc = vm->loader->load(vm->loader, "java/io/PrintStream");
                        LoadedClass *decl = NULL;
                        int fi = -1;
                        if (lc && field_find_chain(vm, lc, "fd", &decl, &fi) == 0)
                        {
                            Obj *po = heap_get(vm, ph);
                            int si = field_instance_slot(vm, decl, fi);
                            if (po && po->slots && si >= 0 && si < po->slot_count)
                                inst_slot_set_int(po, si, 2);
                        }
                    }
                    if (want_err)
                        ss_err = ph;
                    else
                        ss_out = ph;
                }
                if (f->sp >= f->stack_cap)
                    return exec_fail_dbg(vm, __LINE__);
                f->stack[f->sp++] = v_ref(ph);
                break;
            }
            /* java/lang/System.out|err 走普通静态字段：值由 System.<clinit>
               创建的 PrintStream 实例提供（S2 起不再是特判压 null） */
            /* 基本类型 / void 的 Class 字面量：javac 用 Wrapper.TYPE */
            if (strcmp(name, "TYPE") == 0)
            {
                const char *bin = NULL;
                if (strcmp(owner, "java/lang/Integer") == 0)
                    bin = "int";
                else if (strcmp(owner, "java/lang/Long") == 0)
                    bin = "long";
                else if (strcmp(owner, "java/lang/Float") == 0)
                    bin = "float";
                else if (strcmp(owner, "java/lang/Double") == 0)
                    bin = "double";
                else if (strcmp(owner, "java/lang/Boolean") == 0)
                    bin = "boolean";
                else if (strcmp(owner, "java/lang/Byte") == 0)
                    bin = "byte";
                else if (strcmp(owner, "java/lang/Character") == 0)
                    bin = "char";
                else if (strcmp(owner, "java/lang/Short") == 0)
                    bin = "short";
                else if (strcmp(owner, "java/lang/Void") == 0)
                    bin = "void";
                if (bin)
                {
                    int h = vm->intern_class_obj(vm, bin);
                    if (h < 0)
                        return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_ref(h);
                    break;
                }
            }
            LoadedClass *lc = vm->loader->load(vm->loader, owner);
            if (!lc)
                return exec_fail_dbg(vm, __LINE__);
            LoadedClass *decl = NULL;
            int fi = -1;
            if (field_find_chain(vm, lc, name, &decl, &fi) != 0 ||
                !field_is_static(&decl->cf, fi))
            {
                fprintf(stderr, "csgv: unknown static field %s.%s\n", owner, name);
                return exec_fail_dbg(vm, __LINE__);
            }
            /* 初始化的是声明该字段的类，不是引用它的类（JVMS 5.5） */
            ENSURE_INIT_OR_BREAK(vm, decl);
            if (!decl->statics)
                return exec_fail_dbg(vm, __LINE__);
            int ss = field_static_slot(decl, fi);
            if (ss < 0)
                return exec_fail_dbg(vm, __LINE__);
            if (f->owner && &f->owner->cf == f->clazz && idx < f->owner->cf.cp_count)
            {
                const char *_fd = cf_utf8(&decl->cf, decl->cf.fields[fi].desc_index);
                cp_field_fill(f->owner, idx, decl, ss, 1, _fd ? _fd[0] : 'I');
            }
            ClValue *sv = &decl->statics[ss];
            if (sv->kind == VAL_LONG)
            {
                if (push_long(f, sv->ldata) != 0)
                    return exec_fail_dbg(vm, __LINE__);
            }
            else if (sv->kind == VAL_DOUBLE)
            {
                if (push_double(f, sv->ddata) != 0)
                    return exec_fail_dbg(vm, __LINE__);
            }
            else if (sv->kind == VAL_FLOAT)
            {
                f->stack[f->sp++] = v_float(sv->fdata);
            }
            else if (sv->kind == VAL_INT)
            {
                f->stack[f->sp++] = v_int(sv->data);
            }
            else if (sv->kind == VAL_REF)
            {
                f->stack[f->sp++] = v_ref(sv->data);
            }
            else
            {
                f->stack[f->sp++] = v_null();
            }
            break;
        }
        case 0xb3:
        { /* putstatic */
            if (f->pc + 2 > f->code_len || !f->clazz || !vm->loader)
                return exec_fail_dbg(vm, __LINE__);
            uint16_t idx = vm_u2(f->code + f->pc);
            if (f->owner && &f->owner->cf == f->clazz)
            {
                CpFieldRes *_fr = cp_field_slot(f->owner, idx);
                if (_fr && _fr->state == 1 && _fr->is_static &&
                    _fr->decl && _fr->decl->init_state == CL_INIT_DONE &&
                    _fr->decl->statics)
                {
                    char _k = (char)_fr->kind;
                    ClValue *_sv = &_fr->decl->statics[_fr->slot];
                    if (_k == 'J')
                    {
                        int64_t _lv;
                        if (pop_long(f, &_lv) != 0)
                            return exec_fail_dbg(vm, __LINE__);
                        f->pc += 2;
                        _sv->kind = VAL_LONG;
                        _sv->ldata = _lv;
                        _sv[1].kind = VAL_TOP;
                        _sv[1].data = 0;
                    }
                    else if (_k == 'D')
                    {
                        double _dv;
                        if (pop_double(f, &_dv) != 0)
                            return exec_fail_dbg(vm, __LINE__);
                        f->pc += 2;
                        _sv->kind = VAL_DOUBLE;
                        _sv->ddata = _dv;
                        _sv[1].kind = VAL_TOP;
                        _sv[1].data = 0;
                    }
                    else
                    {
                        if (f->sp < 1)
                            return exec_fail_dbg(vm, __LINE__);
                        Value _v = f->stack[--f->sp];
                        f->pc += 2;
                        _sv->kind = _v.kind;
                        if (_v.kind == VAL_FLOAT)
                            _sv->fdata = _v.fdata;
                        else
                            _sv->data = _v.data;
                    }
                    break;
                }
            }
            f->pc += 2;
            const char *name = ref_name(f->clazz, idx);
            const char *owner = f->clazz->ref_class_name(f->clazz, idx);
            const char *fdesc = NULL;
            (void)ref_full(f->clazz, idx, &fdesc);
            if (!name || !owner)
            {
                fprintf(stderr, "csgv: bad putstatic constant\n");
                return exec_fail_dbg(vm, __LINE__);
            }
            LoadedClass *lc = vm->loader->load(vm->loader, owner);
            if (!lc)
                return exec_fail_dbg(vm, __LINE__);
            LoadedClass *decl = NULL;
            int fi = -1;
            if (field_find_chain(vm, lc, name, &decl, &fi) != 0 ||
                !field_is_static(&decl->cf, fi))
            {
                fprintf(stderr, "csgv: unknown static field %s.%s\n", owner, name);
                return exec_fail_dbg(vm, __LINE__);
            }
            /* 初始化的是声明该字段的类，不是引用它的类（JVMS 5.5） */
            ENSURE_INIT_OR_BREAK(vm, decl);
            if (!decl->statics)
                return exec_fail_dbg(vm, __LINE__);
            int ss = field_static_slot(decl, fi);
            if (ss < 0)
                return exec_fail_dbg(vm, __LINE__);
            const char *desc = cf_utf8(&decl->cf, decl->cf.fields[fi].desc_index);
            if (f->owner && &f->owner->cf == f->clazz && idx < f->owner->cf.cp_count)
                cp_field_fill(f->owner, idx, decl, ss, 1, desc ? desc[0] : 'I');
            if (desc && desc[0] == 'J')
            {
                int64_t lv;
                if (pop_long(f, &lv) != 0)
                    return exec_fail_dbg(vm, __LINE__);
                decl->statics[ss].kind = VAL_LONG;
                decl->statics[ss].ldata = lv;
                decl->statics[ss + 1].kind = VAL_TOP;
                decl->statics[ss + 1].data = 0;
            }
            else if (desc && desc[0] == 'D')
            {
                double dv;
                if (pop_double(f, &dv) != 0)
                    return exec_fail_dbg(vm, __LINE__);
                decl->statics[ss].kind = VAL_DOUBLE;
                decl->statics[ss].ddata = dv;
                decl->statics[ss + 1].kind = VAL_TOP;
                decl->statics[ss + 1].data = 0;
            }
            else
            {
                if (f->sp < 1)
                    return exec_fail_dbg(vm, __LINE__);
                Value val = f->stack[--f->sp];
                decl->statics[ss].kind = val.kind;
                if (val.kind == VAL_FLOAT)
                    decl->statics[ss].fdata = val.fdata;
                else
                    decl->statics[ss].data = val.data;
            }
            (void)fdesc;
            break;
        }
        case 0xb4:
        { /* getfield */
            if (f->pc + 2 > f->code_len || f->sp < 1 || !f->clazz ||
                !vm->loader)
            {
                return exec_fail_dbg(vm, __LINE__);
            }
            uint16_t idx = vm_u2(f->code + f->pc);
            if (f->owner && &f->owner->cf == f->clazz)
            {
                CpFieldRes *_fr = cp_field_slot(f->owner, idx);
                if (_fr && _fr->state == 1 && !_fr->is_static)
                {
                    Value _rv = f->stack[f->sp - 1];
                    if (_rv.kind == VAL_REF)
                    {
                        Obj *_io = heap_get(vm, _rv.data);
                        if (_io && _io->slots && _fr->slot >= 0 && _fr->slot < _io->slot_count)
                        {
                            f->pc += 2;
                            f->sp--;
                            Value _sv = inst_slot_load(_io, _fr->slot);
                            if (_sv.kind == VAL_LONG)
                            {
                                if (push_long(f, _sv.ldata) != 0)
                                    return exec_fail_dbg(vm, __LINE__);
                            }
                            else if (_sv.kind == VAL_DOUBLE)
                            {
                                if (push_double(f, _sv.ddata) != 0)
                                    return exec_fail_dbg(vm, __LINE__);
                            }
                            else
                                f->stack[f->sp++] = _sv;
                            break;
                        }
                    }
                }
            }
            f->pc += 2;
            const char *name = ref_name(f->clazz, idx);
            const char *owner = f->clazz->ref_class_name(f->clazz, idx);
            if (!name || !owner)
            {
                fprintf(stderr, "csgv: bad getfield constant\n");
                return exec_fail_dbg(vm, __LINE__);
            }
            Value recv = f->stack[--f->sp];
            if (recv.kind == VAL_NULL)
            {
                if (vm->throw_exception(vm, vm->alloc_exception(vm, "java/lang/NullPointerException"), at) != 0)
                    return exec_fail_dbg(vm, __LINE__);
                break;
            }
            Obj *inst = instance_of(vm, &recv, "getfield");
            if (!inst || !inst->inst_class)
                return exec_fail_dbg(vm, __LINE__);
            /* JVMS 5.4.3.2：字段解析从常量池点名的类开始，而不是接收者的
               实际类。这样 super.x 取到的才是父类那个字段（遮蔽场景）。 */
            LoadedClass *lc = vm->loader->load(vm->loader, owner);
            if (!lc)
                return exec_fail_dbg(vm, __LINE__);
            if (!class_is_subtype(vm, inst->inst_class, lc))
            {
                fprintf(stderr, "csgv: getfield receiver is not a %s\n", owner);
                return exec_fail_dbg(vm, __LINE__);
            }
            LoadedClass *decl = NULL;
            int fi = -1;
            if (field_find_chain(vm, lc, name, &decl, &fi) != 0 ||
                field_is_static(&decl->cf, fi))
            {
                fprintf(stderr, "csgv: unknown instance field '%s'\n", name ? name : "?");
                return exec_fail_dbg(vm, __LINE__);
            }
            int si = field_instance_slot(vm, decl, fi);
            if (f->owner && &f->owner->cf == f->clazz && idx < f->owner->cf.cp_count)
            {
                const char *_fd = cf_utf8(&decl->cf, decl->cf.fields[fi].desc_index);
                cp_field_fill(f->owner, idx, decl, si, 0, _fd ? _fd[0] : 'I');
            }
            Value sv = inst_slot_load(inst, si);
            if (sv.kind == VAL_LONG)
            {
                if (push_long(f, sv.ldata) != 0)
                    return exec_fail_dbg(vm, __LINE__);
            }
            else if (sv.kind == VAL_DOUBLE)
            {
                if (push_double(f, sv.ddata) != 0)
                    return exec_fail_dbg(vm, __LINE__);
            }
            else if (sv.kind == VAL_FLOAT)
            {
                f->stack[f->sp++] = v_float(sv.fdata);
            }
            else if (sv.kind == VAL_INT)
            {
                f->stack[f->sp++] = v_int(sv.data);
            }
            else if (sv.kind == VAL_REF)
            {
                f->stack[f->sp++] = v_ref(sv.data);
            }
            else
            {
                f->stack[f->sp++] = v_null();
            }
            break;
        }
        case 0xb5:
        { /* putfield */
            if (f->pc + 2 > f->code_len || f->sp < 2 || !f->clazz ||
                !vm->loader)
            {
                return exec_fail_dbg(vm, __LINE__);
            }
            uint16_t idx = vm_u2(f->code + f->pc);
            if (f->owner && &f->owner->cf == f->clazz)
            {
                CpFieldRes *_fr = cp_field_slot(f->owner, idx);
                if (_fr && _fr->state == 1 && !_fr->is_static)
                {
                    char _k = (char)_fr->kind;
                    int _wide = (_k == 'J' || _k == 'D');
                    int _need = _wide ? 3 : 2;
                    if (f->sp >= _need)
                    {
                        Value _rv = f->stack[f->sp - _need];
                        if (_rv.kind == VAL_REF)
                        {
                            Obj *_io = heap_get(vm, _rv.data);
                            if (_io && _io->slots && _fr->slot >= 0 &&
                                _fr->slot + (_wide ? 1 : 0) < _io->slot_count)
                            {
                                if (_wide)
                                {
                                    Value _vv = f->stack[f->sp - 2];
                                    if (f->stack[f->sp - 1].kind == VAL_TOP &&
                                        _vv.kind == (_k == 'J' ? VAL_LONG : VAL_DOUBLE))
                                    {
                                        if (_k == 'J')
                                            inst_slot_set_long(_io, _fr->slot, _vv.ldata);
                                        else
                                            inst_slot_set_double(_io, _fr->slot, _vv.ddata);
                                        f->sp -= 3;
                                        f->pc += 2;
                                        break;
                                    }
                                }
                                else
                                {
                                    inst_slot_store(_io, _fr->slot, &f->stack[f->sp - 1]);
                                    f->sp -= 2;
                                    f->pc += 2;
                                    break;
                                }
                            }
                        }
                    }
                }
            }
            f->pc += 2;
            const char *name = ref_name(f->clazz, idx);
            const char *owner = f->clazz->ref_class_name(f->clazz, idx);
            const char *fdesc = NULL;
            (void)ref_full(f->clazz, idx, &fdesc);
            if (!name || !owner)
            {
                fprintf(stderr, "csgv: bad putfield constant\n");
                return exec_fail_dbg(vm, __LINE__);
            }
            /* 先解析字段以知道是否类别 2，再按宽度弹栈 */
            LoadedClass *lc0 = vm->loader->load(vm->loader, owner);
            if (!lc0)
                return exec_fail_dbg(vm, __LINE__);
            LoadedClass *decl0 = NULL;
            int fi0 = -1;
            if (field_find_chain(vm, lc0, name, &decl0, &fi0) != 0 ||
                field_is_static(&decl0->cf, fi0))
            {
                fprintf(stderr, "csgv: unknown instance field '%s'\n", name ? name : "?");
                return exec_fail_dbg(vm, __LINE__);
            }
            const char *desc = cf_utf8(&decl0->cf, decl0->cf.fields[fi0].desc_index);
            int64_t lv = 0;
            double dv = 0.0;
            Value val;
            memset(&val, 0, sizeof(val));
            if (desc && desc[0] == 'J')
            {
                if (pop_long(f, &lv) != 0)
                    return exec_fail_dbg(vm, __LINE__);
            }
            else if (desc && desc[0] == 'D')
            {
                if (pop_double(f, &dv) != 0)
                    return exec_fail_dbg(vm, __LINE__);
            }
            else
            {
                val = f->stack[--f->sp];
            }
            Value recv = f->stack[--f->sp];
            if (recv.kind == VAL_NULL)
            {
                if (vm->throw_exception(vm, vm->alloc_exception(vm, "java/lang/NullPointerException"), at) != 0)
                    return exec_fail_dbg(vm, __LINE__);
                break;
            }
            Obj *inst = instance_of(vm, &recv, "putfield");
            if (!inst || !inst->inst_class || !inst->slots)
                return exec_fail_dbg(vm, __LINE__);
            /* 同 getfield：按点名类解析，super.x = v 才写父类那个槽 */
            if (!class_is_subtype(vm, inst->inst_class, lc0))
            {
                fprintf(stderr, "csgv: putfield receiver is not a %s\n", owner);
                return exec_fail_dbg(vm, __LINE__);
            }
            LoadedClass *decl = decl0;
            int fi = fi0;
            int si = field_instance_slot(vm, decl, fi);
            if (si < 0 || si >= inst->slot_count)
                return exec_fail_dbg(vm, __LINE__);
            if (f->owner && &f->owner->cf == f->clazz && idx < f->owner->cf.cp_count)
                cp_field_fill(f->owner, idx, decl, si, 0, desc ? desc[0] : 'I');
            if (desc && desc[0] == 'J')
            {
                inst_slot_set_long(inst, si, lv);
            }
            else if (desc && desc[0] == 'D')
            {
                inst_slot_set_double(inst, si, dv);
            }
            else
            {
                inst_slot_store(inst, si, &val);
            }
            (void)fdesc;
            break;
        }
        case 0xb6:
        { /* invokevirtual */
            if (f->pc + 2 > f->code_len || !f->clazz)
                return exec_fail_dbg(vm, __LINE__);

            uint16_t idx = vm_u2(f->code + f->pc);
            CpMethodRes *_mres = (f->owner && &f->owner->cf == f->clazz)
                                     ? cp_method_slot(f->owner, idx)
                                     : NULL;
            if (_mres)
            {
                if (_mres->fast_tag != 0 && f->sp >= _mres->argc + 1)
                {
                    if (_mres->fast_tag == 1)
                    {
                        unsigned long _es = exc_dispatch_seq_get();
                        int _sbi = string_virtual_builtin(vm, f, _mres->owner, _mres->name,
                                                          _mres->desc, _mres->argc, at,
                                                          _mres->sv_tag);
                        if (_sbi < 0)
                            return exec_fail_dbg(vm, __LINE__);
                        if (_sbi > 0)
                        {
                            /* 内建可能以抛异常作为处理结果：异常分派已把 pc 改为 handler */
                            if (exc_dispatch_seq_get() == _es)
                                f->pc += 2;
                            break;
                        }
                        if (_mres->pad0)
                        {
                            int _vfr = virt_fast_builtin(vm, f, _mres);
                            if (_vfr < 0)
                                return exec_fail_dbg(vm, __LINE__);
                            if (_vfr > 0)
                            {
                                f->pc += 2;
                                break;
                            }
                        }
                    }
                    else if (_mres->fast_tag == 7)
                    {
                        int _vfr = virt_fast_builtin(vm, f, _mres);
                        if (_vfr < 0)
                            return exec_fail_dbg(vm, __LINE__);
                        if (_vfr > 0)
                        {
                            f->pc += 2;
                            break;
                        }
                    }
                    else if (_mres->fast_tag == 3)
                    {
                        f->pc += 2;
                        if (unsafe_invoke_fast(vm, f, _mres, at) != 0)
                            return exec_fail_dbg(vm, __LINE__);
                        break;
                    }
                    else if (_mres->fast_tag == 4)
                    {
                        if (base64_encode_block_fast(vm, f) > 0)
                        {
                            f->pc += 2;
                            break;
                        }
                    }
                    else if (_mres->fast_tag == 5)
                    {
                        Value _vrv = f->stack[f->sp - 1 - _mres->argc];
                        Obj *_vro = (_vrv.kind == VAL_REF) ? heap_get(vm, _vrv.data) : NULL;
                        if (_vro && _vro->kind == OBJ_VAR_HANDLE)
                        {
                            f->pc += 2;
                            if (var_handle_invoke(vm, f, _mres->name, _mres->desc, _mres->argc) != 0)
                                return exec_fail_dbg(vm, __LINE__);
                            break;
                        }
                    }
                    else if (_mres->fast_tag == 6)
                    {
                        Value _frv = f->stack[f->sp - 1 - _mres->argc];
                        Obj *_fro = (_frv.kind == VAL_REF) ? heap_get(vm, _frv.data) : NULL;
                        if (_fro && _fro->kind == OBJ_VAR_HANDLE)
                        {
                            f->pc += 2;
                            if (field_updater_invoke(vm, f, _mres->name, _mres->desc, _mres->argc) != 0)
                                return exec_fail_dbg(vm, __LINE__);
                            break;
                        }
                    }
                }
                if (_mres->state == 1 && _mres->kind == 0 &&
                    _mres->ic_recv && f->sp >= _mres->argc + 1)
                {
                    int _ac = _mres->argc;
                    Value _rv = f->stack[f->sp - 1 - _ac];
                    LoadedClass *_td = NULL;
                    const MethodInfo *_tm = NULL;
                    Obj *_ri = (_rv.kind == VAL_REF) ? heap_get(vm, _rv.data) : NULL;
                    if (_ri && _ri->kind == OBJ_STRING && !_ri->is_fake &&
                        _mres->ic_recv && _mres->ic_recv->is_string_class &&
                        string_materialize_real(vm, _rv.data) == 0)
                        _ri = heap_get(vm, _rv.data);
                    if (_ri && _ri->kind == OBJ_INSTANCE && !_ri->is_fake && _ri->inst_class &&
                        cp_pic_lookup(_mres, _ri->inst_class, &_td, &_tm) &&
                        !_ri->inst_class->is_inet_class)
                    {
                        if (_tm->access_flags & ACC_NATIVE)
                        {
                            f->pc += 2;
                            if (native_invoke(vm, f, _td, _tm, _ac, 1, at) != 0)
                                return exec_fail_dbg(vm, __LINE__);
                            break;
                        }
                        if (!(_tm->access_flags & ACC_ABSTRACT) && _tm->code)
                        {
                            int _triv = vm_try_trivial_call(f, _tm, _td, _ri, _ac, 1);
                            if (_triv < 0)
                                return exec_fail_dbg(vm, __LINE__);
                            if (_triv > 0)
                            {
                                f->pc += 2;
                                break;
                            }
                            if (vm->frame_count >= FRAME_CAP)
                            {
                                fprintf(stderr, "csgv: call stack overflow\n");
                                return exec_fail_dbg(vm, __LINE__);
                            }
                            Frame _nf;
                            f->pc += 2;
                            if (frame_begin_call(vm, &_nf, _tm, _td, f, _ac, 1, at) != 0)
                                return exec_fail_dbg(vm, __LINE__);
                            if (frame_enter_sync(vm, &_nf) != 0)
                            {
                                frame_release(&_nf);
                                return exec_fail_dbg(vm, __LINE__);
                            }
                            vm->frames[vm->frame_count++] = _nf;
                            break;
                        }
                    }
                }
            }
            {
                int _sr = vm_invokevirtual_slow(vm, f, idx, _mres, at);
                if (_sr != 0)
                    return _sr;
                break;
            }
        }
        case 0xb7:
        { /* invokespecial */
            if (f->pc + 2 > f->code_len || !f->clazz || !vm->loader)
                return exec_fail_dbg(vm, __LINE__);
            uint16_t idx = vm_u2(f->code + f->pc);
            CpMethodRes *_mres = (f->owner && &f->owner->cf == f->clazz)
                                     ? cp_method_slot(f->owner, idx)
                                     : NULL;
            if (_mres && _mres->fast_tag == 4 && base64_encode_block_fast(vm, f) > 0)
            {
                f->pc += 2;
                break;
            }
            if (_mres && _mres->state == 1 && _mres->kind == 1 &&
                _mres->m && _mres->lc && _mres->decl &&
                _mres->lc->init_state == CL_INIT_DONE &&
                _mres->decl->init_state == CL_INIT_DONE &&
                f->sp >= _mres->argc + 1)
            {
                int _ac = _mres->argc;
                Value _sv = f->stack[f->sp - 1 - _ac];
                if (_sv.kind == VAL_REF)
                {
                    const MethodInfo *_tm = _mres->m;
                    if (_tm->access_flags & ACC_NATIVE)
                    {
                        f->pc += 2;
                        if (native_invoke(vm, f, _mres->decl, _tm, _ac, 1, at) != 0)
                            return exec_fail_dbg(vm, __LINE__);
                        break;
                    }
                    if (_tm->code)
                    {
                        Obj *_sri = heap_get(vm, _sv.data);
                        int _triv = vm_try_trivial_call(f, _tm, _mres->decl,
                                                        (_sri && _sri->kind == OBJ_INSTANCE) ? _sri : NULL,
                                                        _ac, 1);
                        if (_triv < 0)
                            return exec_fail_dbg(vm, __LINE__);
                        if (_triv > 0)
                        {
                            f->pc += 2;
                            break;
                        }
                        if (vm->frame_count >= FRAME_CAP)
                        {
                            fprintf(stderr, "csgv: call stack overflow\n");
                            return exec_fail_dbg(vm, __LINE__);
                        }
                        Frame _nf;
                        f->pc += 2;
                        if (frame_begin_call(vm, &_nf, _tm, _mres->decl, f, _ac, 1, at) != 0)
                            return exec_fail_dbg(vm, __LINE__);
                        if (frame_enter_sync(vm, &_nf) != 0)
                        {
                            frame_release(&_nf);
                            return exec_fail_dbg(vm, __LINE__);
                        }
                        vm->frames[vm->frame_count++] = _nf;
                        break;
                    }
                }
            }
            {
                int _sr = vm_invokespecial_slow(vm, f, idx, _mres, at);
                if (_sr != 0)
                    return _sr;
                break;
            }
        }
        case 0xb8:
        { /* invokestatic */
            if (f->pc + 2 > f->code_len || !f->clazz || !vm->loader)
                return exec_fail_dbg(vm, __LINE__);
            uint16_t idx = vm_u2(f->code + f->pc);
            CpMethodRes *_mres = (f->owner && &f->owner->cf == f->clazz)
                                     ? cp_method_slot(f->owner, idx)
                                     : NULL;
            if (_mres)
            {
                if (_mres->state == 1 && _mres->kind == 2 && _mres->is_static &&
                    !(_mres->decl && _mres->decl->is_inet_class) &&
                    _mres->m && _mres->lc && _mres->decl &&
                    _mres->lc->init_state == CL_INIT_DONE &&
                    _mres->decl->init_state == CL_INIT_DONE &&
                    f->sp >= _mres->argc)
                {
                    int _ac = _mres->argc;
                    const MethodInfo *_tm = _mres->m;
                    if (_tm->access_flags & ACC_NATIVE)
                    {
                        f->pc += 2;
                        if (native_invoke(vm, f, _mres->decl, _tm, _ac, 0, at) != 0)
                            return exec_fail_dbg(vm, __LINE__);
                        break;
                    }
                    if (_tm->code)
                    {
                        int _triv = vm_try_trivial_call(f, _tm, _mres->decl, NULL, _ac, 0);
                        if (_triv < 0)
                            return exec_fail_dbg(vm, __LINE__);
                        if (_triv > 0)
                        {
                            f->pc += 2;
                            break;
                        }
                        if (vm->frame_count >= FRAME_CAP)
                        {
                            fprintf(stderr, "csgv: call stack overflow\n");
                            return exec_fail_dbg(vm, __LINE__);
                        }
                        Frame _nf;
                        f->pc += 2;
                        if (frame_begin_call(vm, &_nf, _tm, _mres->decl, f, _ac, 0, at) != 0)
                            return exec_fail_dbg(vm, __LINE__);
                        if (frame_enter_sync(vm, &_nf) != 0)
                        {
                            frame_release(&_nf);
                            return exec_fail_dbg(vm, __LINE__);
                        }
                        vm->frames[vm->frame_count++] = _nf;
                        break;
                    }
                }
                else if (_mres->fast_tag == 8 && f->sp >= _mres->argc)
                {
                    f->pc += 2;
                    if (static_fast_builtin(vm, f, _mres, at) != 0)
                        return exec_fail_dbg(vm, __LINE__);
                    break;
                }
                else if (_mres->fast_tag == 2 && _mres->lc &&
                         _mres->lc->init_state == CL_INIT_DONE && f->sp >= _mres->argc)
                {
                    unsigned long _es = exc_dispatch_seq_get();
                    int _sbi = string_static_builtin(vm, f, _mres->owner, _mres->name,
                                                     _mres->desc, _mres->argc, &_mres->sv_tag);
                    if (_sbi < 0)
                        return exec_fail_dbg(vm, __LINE__);
                    if (_sbi > 0)
                    {
                        if (exc_dispatch_seq_get() == _es)
                            f->pc += 2;
                        break;
                    }
                }
            }
            {
                int _sr = vm_invokestatic_slow(vm, f, idx, _mres, at);
                if (_sr != 0)
                    return _sr;
                break;
            }
        }
        case 0xb9:
        { /* invokeinterface：index + count + 0 */
            if (f->pc + 4 > f->code_len || !f->clazz || !vm->loader)
                return exec_fail_dbg(vm, __LINE__);

            uint16_t idx = vm_u2(f->code + f->pc);
            CpMethodRes *_mres = (f->owner && &f->owner->cf == f->clazz)
                                     ? cp_method_slot(f->owner, idx)
                                     : NULL;
            if (_mres && _mres->state == 1 && _mres->kind == 3 &&
                _mres->ic_recv && f->sp >= _mres->argc + 1)
            {
                int _ac = _mres->argc;
                Value _rv = f->stack[f->sp - 1 - _ac];
                if (_rv.kind == VAL_REF)
                {
                    Obj *_ri = heap_get(vm, _rv.data);
                    LoadedClass *_td = NULL;
                    const MethodInfo *_tm = NULL;
                    if (_ri && _ri->kind == OBJ_STRING && !_ri->is_fake &&
                        _mres->ic_recv && _mres->ic_recv->is_string_class &&
                        string_materialize_real(vm, _rv.data) == 0)
                        _ri = heap_get(vm, _rv.data);
                    if (_ri && _ri->kind == OBJ_INSTANCE && !_ri->is_fake && _ri->inst_class &&
                        cp_pic_lookup(_mres, _ri->inst_class, &_td, &_tm))
                    {
                        if (_tm->access_flags & ACC_NATIVE)
                        {
                            f->pc += 4;
                            if (native_invoke(vm, f, _td, _tm, _ac, 1, at) != 0)
                                return exec_fail_dbg(vm, __LINE__);
                            break;
                        }
                        if (!(_tm->access_flags & ACC_ABSTRACT) && _tm->code)
                        {
                            int _triv = vm_try_trivial_call(f, _tm, _td, _ri, _ac, 1);
                            if (_triv < 0)
                                return exec_fail_dbg(vm, __LINE__);
                            if (_triv > 0)
                            {
                                f->pc += 4;
                                break;
                            }
                            if (vm->frame_count >= FRAME_CAP)
                            {
                                fprintf(stderr, "csgv: call stack overflow\n");
                                return exec_fail_dbg(vm, __LINE__);
                            }
                            Frame _nf;
                            f->pc += 4;
                            if (frame_begin_call(vm, &_nf, _tm, _td, f, _ac, 1, at) != 0)
                                return exec_fail_dbg(vm, __LINE__);
                            if (frame_enter_sync(vm, &_nf) != 0)
                            {
                                frame_release(&_nf);
                                return exec_fail_dbg(vm, __LINE__);
                            }
                            vm->frames[vm->frame_count++] = _nf;
                            break;
                        }
                    }
                }
            }
            {
                int _sr = vm_invokeinterface_slow(vm, f, idx, _mres, at);
                if (_sr != 0)
                    return _sr;
                break;
            }
        }
        case 0xba:
        { /* invokedynamic */
            if (f->pc + 4 > f->code_len || !f->clazz)
                return exec_fail_dbg(vm, __LINE__);
            uint16_t idx = vm_u2(f->code + f->pc);
            /* JVMS 6.5：后两个字节必须为 0，留给将来使用 */
            if (f->code[f->pc + 2] != 0 || f->code[f->pc + 3] != 0)
            {
                fprintf(stderr, "csgv: invokedynamic: nonzero reserved bytes\n");
                return exec_fail_dbg(vm, __LINE__);
            }
            f->pc += 4;
            struct CsgCallSite *cs = NULL;
            if (indy_link(vm, f->owner, idx, &cs) != 0)
                return exec_fail_dbg(vm, __LINE__);
            if (indy_invoke(vm, f, cs) != 0)
                return exec_fail_dbg(vm, __LINE__);
            break;
        }
        case 0xad:
        { /* lreturn */
            int64_t lv;
            if (pop_long(f, &lv) != 0)
                return exec_fail_dbg(vm, __LINE__);
            if (vm->frame_count == 1)
            {
                frame_leave_sync(vm, f);
                printf("Result: %" PRId64 "\n", lv);
                return 0;
            }
            frame_pop(vm, f);
            Frame *caller = &vm->frames[vm->frame_count - 1];
            if (push_long(caller, lv) != 0)
                return exec_fail_dbg(vm, __LINE__);
            break;
        }
        case 0xaf:
        { /* dreturn */
            double dv;
            if (pop_double(f, &dv) != 0)
                return exec_fail_dbg(vm, __LINE__);
            if (vm->frame_count == 1)
            {
                frame_leave_sync(vm, f);
                printf("Result: ");
                print_double(dv);
                return 0;
            }
            frame_pop(vm, f);
            Frame *caller = &vm->frames[vm->frame_count - 1];
            if (push_double(caller, dv) != 0)
                return exec_fail_dbg(vm, __LINE__);
            break;
        }
        case 0xac: /* ireturn */
        case 0xae: /* freturn */
        case 0xb0:
        { /* areturn：返回引用，javac 用于返回 String/对象的方法 */
            if (f->sp < 1)
                return exec_fail_dbg(vm, __LINE__);
            Value value = f->stack[--f->sp];
            if (vm->frame_count == 1)
            {
                frame_leave_sync(vm, f);
                if (op == 0xb0)
                    printf("Result: <reference>\n");
                else if (value.kind == VAL_INT)
                    printf("Result: %d\n", value.data);
                else if (value.kind == VAL_FLOAT)
                {
                    printf("Result: ");
                    print_float(value.fdata);
                }
                else
                    printf("Result: <reference>\n");
                return 0;
            }
            frame_pop(vm, f);
            Frame *caller = &vm->frames[vm->frame_count - 1];
            if (caller->sp >= caller->stack_cap)
                return exec_fail_dbg(vm, __LINE__);
            caller->stack[caller->sp++] = value;
            break;
        }
        case 0x57: /* pop */
            if (f->sp < 1)
                return exec_fail_dbg(vm, __LINE__);
            f->sp--;
            break;
        case 0x58: /* pop2：类别 2 值占两槽，或连弹两个类别 1 */
            if (f->sp < 2)
                return exec_fail_dbg(vm, __LINE__);
            f->sp -= 2;
            break;
        case 0x59:
        { /* dup */
            if (f->sp < 1)
                return exec_fail_dbg(vm, __LINE__);
            if (f->sp >= f->stack_cap)
                return exec_fail_dbg(vm, __LINE__);
            f->stack[f->sp] = f->stack[f->sp - 1];
            f->sp++;
            break;
        }
        case 0x5a:
        { /* dup_x1 */
            if (f->sp < 2 || f->sp >= f->stack_cap)
                return exec_fail_dbg(vm, __LINE__);
            Value v1 = f->stack[f->sp - 1], v2 = f->stack[f->sp - 2];
            f->stack[f->sp - 2] = v1;
            f->stack[f->sp - 1] = v2;
            f->stack[f->sp++] = v1;
            break;
        }
        case 0x5b:
        { /* dup_x2 */
            if (f->sp < 3 || f->sp >= f->stack_cap)
                return exec_fail_dbg(vm, __LINE__);
            Value v1 = f->stack[f->sp - 1];
            f->stack[f->sp - 1] = f->stack[f->sp - 2];
            f->stack[f->sp - 2] = f->stack[f->sp - 3];
            f->stack[f->sp - 3] = v1;
            f->stack[f->sp++] = v1;
            break;
        }
        case 0x5c:
        { /* dup2 */
            if (f->sp < 2 || f->sp + 2 > f->stack_cap)
                return exec_fail_dbg(vm, __LINE__);
            f->stack[f->sp] = f->stack[f->sp - 2];
            f->stack[f->sp + 1] = f->stack[f->sp - 1];
            f->sp += 2;
            break;
        }
        case 0x5d:
        { /* dup2_x1 */
            if (f->sp < 3 || f->sp + 2 > f->stack_cap)
                return exec_fail_dbg(vm, __LINE__);
            Value v1 = f->stack[f->sp - 1], v2 = f->stack[f->sp - 2];
            f->stack[f->sp - 1] = f->stack[f->sp - 3];
            f->stack[f->sp - 3] = v2;
            f->stack[f->sp - 2] = v1;
            f->stack[f->sp] = v2;
            f->stack[f->sp + 1] = v1;
            f->sp += 2;
            break;
        }
        case 0x5e:
        { /* dup2_x2 */
            if (f->sp < 4 || f->sp + 2 > f->stack_cap)
                return exec_fail_dbg(vm, __LINE__);
            Value v1 = f->stack[f->sp - 1], v2 = f->stack[f->sp - 2];
            f->stack[f->sp - 1] = f->stack[f->sp - 3];
            f->stack[f->sp - 2] = f->stack[f->sp - 4];
            f->stack[f->sp - 4] = v2;
            f->stack[f->sp - 3] = v1;
            f->stack[f->sp] = v2;
            f->stack[f->sp + 1] = v1;
            f->sp += 2;
            break;
        }
        case 0x5f:
        { /* swap */
            if (f->sp < 2)
                return exec_fail_dbg(vm, __LINE__);
            Value t = f->stack[f->sp - 1];
            f->stack[f->sp - 1] = f->stack[f->sp - 2];
            f->stack[f->sp - 2] = t;
            break;
        }
        case 0xbb:
        { /* new */
            if (f->pc + 2 > f->code_len || !f->clazz || !vm->loader)
                return exec_fail_dbg(vm, __LINE__);
            uint16_t cls_idx = vm_u2(f->code + f->pc);
            if (f->owner && &f->owner->cf == f->clazz)
            {
                CpClassRes *_cr = cp_class_slot(f->owner, cls_idx);
                if (_cr && _cr->lc && _cr->lc->init_state == CL_INIT_DONE)
                {
                    LoadedClass *_lc = _cr->lc;
                    int _h = vm->heap_alloc(vm, OBJ_INSTANCE);
                    if (_h < 0)
                        return exec_fail_dbg(vm, __LINE__);
                    (*heap_at(vm, _h)).inst_class = _lc;
                    if (init_instance_slots(vm, &(*heap_at(vm, _h)), _lc) != 0)
                        return exec_fail_dbg(vm, __LINE__);
                    f->pc += 2;
                    f->stack[f->sp++] = v_ref(_h);
                    break;
                }
            }
            f->pc += 2;
            const char *owner = NULL;
            if (cls_idx > 0 && cls_idx < f->clazz->cp_count &&
                f->clazz->cp[cls_idx].tag == 7)
            {
                owner = cf_utf8(f->clazz,
                                f->clazz->cp[cls_idx].u.class_ref.name_index);
            }
            if (!owner)
            {
                fprintf(stderr, "csgv: bad new class reference\n");
                return exec_fail_dbg(vm, __LINE__);
            }
            LoadedClass *lc = vm->loader->load(vm->loader, owner);
            if (!lc)
                return exec_fail_dbg(vm, __LINE__);
            ENSURE_INIT_OR_BREAK(vm, lc);
            if (f->owner && &f->owner->cf == f->clazz)
            {
                CpClassRes *_cr = cp_class_slot(f->owner, cls_idx);
                if (_cr && !_cr->lc)
                    _cr->lc = lc;
            }
            int h = vm->heap_alloc(vm, OBJ_INSTANCE);
            if (h < 0)
                return exec_fail_dbg(vm, __LINE__);
            (*heap_at(vm, h)).inst_class = lc;
            if (init_instance_slots(vm, &(*heap_at(vm, h)), lc) != 0)
                return exec_fail_dbg(vm, __LINE__);
            f->stack[f->sp++] = v_ref(h);
            break;
        }
        case 0xbc:
        { /* newarray：int/long/float/double/byte/char/short */
            if (f->pc + 1 > f->code_len || f->sp < 1)
                return exec_fail_dbg(vm, __LINE__);
            uint8_t atype = f->code[f->pc++];
            int32_t len;
            if (value_as_int(&f->stack[f->sp - 1], &len))
                return exec_fail_dbg(vm, __LINE__);
            ObjKind kind = OBJ_FREE;
            if (atype == 10)
                kind = OBJ_INT_ARRAY;
            else if (atype == 11)
                kind = OBJ_LONG_ARRAY;
            else if (atype == 6)
                kind = OBJ_FLOAT_ARRAY;
            else if (atype == 7)
                kind = OBJ_DOUBLE_ARRAY;
            else if (atype == 8 || atype == 4)
                kind = OBJ_BYTE_ARRAY;
            else if (atype == 5)
                kind = OBJ_CHAR_ARRAY;
            else if (atype == 9)
                kind = OBJ_SHORT_ARRAY;
            else
            {
                fprintf(stderr, "csgv: unsupported array element type %u\n", atype);
                return exec_fail_dbg(vm, __LINE__);
            }
            if (len < 0)
            {
                fprintf(stderr, "csgv: negative array size: %d\n", len);
                return exec_fail_dbg(vm, __LINE__);
            }
            int h = vm->heap_alloc(vm, kind);
            if (h < 0)
                return exec_fail_dbg(vm, __LINE__);
            (*heap_at(vm, h)).length = len;
            if (kind == OBJ_LONG_ARRAY)
            {
                (*heap_at(vm, h)).longs =
                    calloc((size_t)(len > 0 ? len : 1), sizeof(int64_t));
                if (!(*heap_at(vm, h)).longs)
                {
                    fprintf(stderr, "csgv: out of memory\n");
                    return exec_fail_dbg(vm, __LINE__);
                }
            }
            else if (kind == OBJ_FLOAT_ARRAY)
            {
                (*heap_at(vm, h)).floats =
                    calloc((size_t)(len > 0 ? len : 1), sizeof(float));
                if (!(*heap_at(vm, h)).floats)
                {
                    fprintf(stderr, "csgv: out of memory\n");
                    return exec_fail_dbg(vm, __LINE__);
                }
            }
            else if (kind == OBJ_DOUBLE_ARRAY)
            {
                (*heap_at(vm, h)).doubles =
                    calloc((size_t)(len > 0 ? len : 1), sizeof(double));
                if (!(*heap_at(vm, h)).doubles)
                {
                    fprintf(stderr, "csgv: out of memory\n");
                    return exec_fail_dbg(vm, __LINE__);
                }
            }
            else
            {
                (*heap_at(vm, h)).ints =
                    calloc((size_t)(len > 0 ? len : 1), sizeof(int32_t));
                if (!(*heap_at(vm, h)).ints)
                {
                    fprintf(stderr, "csgv: out of memory\n");
                    return exec_fail_dbg(vm, __LINE__);
                }
            }
            f->sp--;
            f->stack[f->sp++] = v_ref(h);
            break;
        }
        case 0xc5:
        { /* multianewarray：dims=1..3；rank=2/3（锯齿可少于 rank） */
            if (f->pc + 3 > f->code_len || !f->clazz)
                return exec_fail_dbg(vm, __LINE__);
            uint16_t cls = vm_u2(f->code + f->pc);
            f->pc += 2;
            uint8_t dimensions = f->code[f->pc++];
            if (dimensions < 1 || dimensions > 3)
            {
                fprintf(stderr, "csgv: multianewarray dims=%u not supported\n", dimensions);
                return exec_fail_dbg(vm, __LINE__);
            }
            if (f->sp < (int)dimensions)
                return exec_fail_dbg(vm, __LINE__);
            const char *cls_name = cp_class_utf8(f->clazz, cls);
            int brackets = 0;
            while (cls_name && cls_name[brackets] == '[')
                brackets++;
            if (brackets < 2 || brackets > 3 || !cls_name)
            {
                fprintf(stderr, "csgv: unsupported multianewarray class %s\n",
                        cls_name ? cls_name : "?");
                return exec_fail_dbg(vm, __LINE__);
            }
            const char *leaf = cls_name + brackets;
            ObjKind leaf_kind = OBJ_FREE;
            char *leaf_cls = NULL; /* 引用组件类名；String/基本类型为 NULL */
            if (strcmp(leaf, "I") == 0)
                leaf_kind = OBJ_INT_ARRAY;
            else if (strcmp(leaf, "J") == 0)
                leaf_kind = OBJ_LONG_ARRAY;
            else if (strcmp(leaf, "F") == 0)
                leaf_kind = OBJ_FLOAT_ARRAY;
            else if (strcmp(leaf, "D") == 0)
                leaf_kind = OBJ_DOUBLE_ARRAY;
            else if (strcmp(leaf, "B") == 0)
                leaf_kind = OBJ_BYTE_ARRAY;
            else if (strcmp(leaf, "C") == 0)
                leaf_kind = OBJ_CHAR_ARRAY;
            else if (strcmp(leaf, "S") == 0)
                leaf_kind = OBJ_SHORT_ARRAY;
            else if (strncmp(leaf, "Ljava/lang/String;", 18) == 0 && !leaf[18])
                leaf_kind = OBJ_STRING_ARRAY;
            else if (leaf[0] == 'L')
            {
                const char *end = strchr(leaf, ';');
                if (!end || end[1] != 0)
                {
                    fprintf(stderr, "csgv: unsupported multianewarray class %s\n",
                            cls_name);
                    return exec_fail_dbg(vm, __LINE__);
                }
                size_t n = (size_t)(end - (leaf + 1));
                leaf_cls = malloc(n + 1);
                if (!leaf_cls)
                {
                    fprintf(stderr, "csgv: out of memory\n");
                    return exec_fail_dbg(vm, __LINE__);
                }
                memcpy(leaf_cls, leaf + 1, n);
                leaf_cls[n] = 0;
                leaf_kind = OBJ_REF_ARRAY;
            }
            else
            {
                fprintf(stderr, "csgv: unsupported multianewarray class %s\n",
                        cls_name);
                return exec_fail_dbg(vm, __LINE__);
            }
            int32_t sz[3] = {0, 0, 0};
            for (uint8_t di = 0; di < dimensions; di++)
            {
                if (value_as_int(&f->stack[f->sp - (int)dimensions + (int)di],
                                 &sz[di]))
                {
                    free(leaf_cls);
                    return exec_fail_dbg(vm, __LINE__);
                }
                if (sz[di] < 0)
                {
                    free(leaf_cls);
                    fprintf(stderr, "csgv: negative array size\n");
                    return exec_fail_dbg(vm, __LINE__);
                }
            }
            int outer_h = vm->heap_alloc(vm, OBJ_REF_ARRAY);
            if (outer_h < 0)
            {
                free(leaf_cls);
                return exec_fail_dbg(vm, __LINE__);
            }
            (*heap_at(vm, outer_h)).length = sz[0];
            (*heap_at(vm, outer_h)).refs =
                malloc((size_t)(sz[0] > 0 ? sz[0] : 1) * sizeof(int32_t));
            if (!(*heap_at(vm, outer_h)).refs)
            {
                free(leaf_cls);
                fprintf(stderr, "csgv: out of memory\n");
                return exec_fail_dbg(vm, __LINE__);
            }
            if (brackets == 2)
            {
                /* 二维：外层 elem_kind 直接是一维数组 kind */
                (*heap_at(vm, outer_h)).elem_kind = (uint8_t)leaf_kind;
                (*heap_at(vm, outer_h)).elem_cls = leaf_cls;
                leaf_cls = NULL;
                if (dimensions == 1)
                {
                    for (int32_t i = 0; i < sz[0]; i++)
                        (*heap_at(vm, outer_h)).refs[i] = -1;
                    f->sp -= 1;
                    f->stack[f->sp++] = v_ref(outer_h);
                    break;
                }
                for (int32_t i = 0; i < sz[0]; i++)
                {
                    int ih = vm->heap_alloc(vm, leaf_kind);
                    if (ih < 0)
                        return exec_fail_dbg(vm, __LINE__);
                    (*heap_at(vm, ih)).length = sz[1];
                    if (leaf_kind == OBJ_STRING_ARRAY || leaf_kind == OBJ_REF_ARRAY)
                    {
                        if (leaf_kind == OBJ_REF_ARRAY)
                        {
                            (*heap_at(vm, ih)).elem_kind = OBJ_INSTANCE;
                            (*heap_at(vm, ih)).elem_cls =
                                vm_dup_str((*heap_at(vm, outer_h)).elem_cls);
                            if (!(*heap_at(vm, ih)).elem_cls)
                            {
                                fprintf(stderr, "csgv: out of memory\n");
                                return exec_fail_dbg(vm, __LINE__);
                            }
                        }
                        (*heap_at(vm, ih)).refs =
                            malloc((size_t)(sz[1] > 0 ? sz[1] : 1) * sizeof(int32_t));
                        if (!(*heap_at(vm, ih)).refs)
                        {
                            fprintf(stderr, "csgv: out of memory\n");
                            return exec_fail_dbg(vm, __LINE__);
                        }
                        for (int32_t j = 0; j < sz[1]; j++)
                            (*heap_at(vm, ih)).refs[j] = -1;
                    }
                    else if (leaf_kind == OBJ_LONG_ARRAY)
                    {
                        (*heap_at(vm, ih)).longs =
                            calloc((size_t)(sz[1] > 0 ? sz[1] : 1), sizeof(int64_t));
                        if (!(*heap_at(vm, ih)).longs)
                        {
                            fprintf(stderr, "csgv: out of memory\n");
                            return exec_fail_dbg(vm, __LINE__);
                        }
                    }
                    else if (leaf_kind == OBJ_FLOAT_ARRAY)
                    {
                        (*heap_at(vm, ih)).floats =
                            calloc((size_t)(sz[1] > 0 ? sz[1] : 1), sizeof(float));
                        if (!(*heap_at(vm, ih)).floats)
                        {
                            fprintf(stderr, "csgv: out of memory\n");
                            return exec_fail_dbg(vm, __LINE__);
                        }
                    }
                    else if (leaf_kind == OBJ_DOUBLE_ARRAY)
                    {
                        (*heap_at(vm, ih)).doubles =
                            calloc((size_t)(sz[1] > 0 ? sz[1] : 1), sizeof(double));
                        if (!(*heap_at(vm, ih)).doubles)
                        {
                            fprintf(stderr, "csgv: out of memory\n");
                            return exec_fail_dbg(vm, __LINE__);
                        }
                    }
                    else
                    {
                        (*heap_at(vm, ih)).ints =
                            calloc((size_t)(sz[1] > 0 ? sz[1] : 1), sizeof(int32_t));
                        if (!(*heap_at(vm, ih)).ints)
                        {
                            fprintf(stderr, "csgv: out of memory\n");
                            return exec_fail_dbg(vm, __LINE__);
                        }
                    }
                    (*heap_at(vm, outer_h)).refs[i] = ih;
                }
                f->sp -= 2;
                f->stack[f->sp++] = v_ref(outer_h);
                break;
            }
            /* 三维：外层 elem_cls 存完整组件二进制名（如 [[I / [[LFoo;） */
            (*heap_at(vm, outer_h)).elem_kind = OBJ_REF_ARRAY;
            (*heap_at(vm, outer_h)).elem_cls = vm_dup_str(cls_name + 1);
            if (!(*heap_at(vm, outer_h)).elem_cls)
            {
                free(leaf_cls);
                fprintf(stderr, "csgv: out of memory\n");
                return exec_fail_dbg(vm, __LINE__);
            }
            if (dimensions == 1)
            {
                for (int32_t i = 0; i < sz[0]; i++)
                    (*heap_at(vm, outer_h)).refs[i] = -1;
                free(leaf_cls);
                f->sp -= 1;
                f->stack[f->sp++] = v_ref(outer_h);
                break;
            }
            for (int32_t i = 0; i < sz[0]; i++)
            {
                int mh = vm->heap_alloc(vm, OBJ_REF_ARRAY);
                if (mh < 0)
                {
                    free(leaf_cls);
                    return exec_fail_dbg(vm, __LINE__);
                }
                (*heap_at(vm, mh)).length = sz[1];
                (*heap_at(vm, mh)).elem_kind = (uint8_t)leaf_kind;
                if (leaf_kind == OBJ_REF_ARRAY)
                {
                    (*heap_at(vm, mh)).elem_cls = vm_dup_str(leaf_cls);
                    if (!(*heap_at(vm, mh)).elem_cls)
                    {
                        free(leaf_cls);
                        fprintf(stderr, "csgv: out of memory\n");
                        return exec_fail_dbg(vm, __LINE__);
                    }
                }
                (*heap_at(vm, mh)).refs =
                    malloc((size_t)(sz[1] > 0 ? sz[1] : 1) * sizeof(int32_t));
                if (!(*heap_at(vm, mh)).refs)
                {
                    free(leaf_cls);
                    fprintf(stderr, "csgv: out of memory\n");
                    return exec_fail_dbg(vm, __LINE__);
                }
                if (dimensions == 2)
                {
                    for (int32_t j = 0; j < sz[1]; j++)
                        (*heap_at(vm, mh)).refs[j] = -1;
                }
                else
                {
                    for (int32_t j = 0; j < sz[1]; j++)
                    {
                        int ih = vm->heap_alloc(vm, leaf_kind);
                        if (ih < 0)
                        {
                            free(leaf_cls);
                            return exec_fail_dbg(vm, __LINE__);
                        }
                        (*heap_at(vm, ih)).length = sz[2];
                        if (leaf_kind == OBJ_STRING_ARRAY ||
                            leaf_kind == OBJ_REF_ARRAY)
                        {
                            if (leaf_kind == OBJ_REF_ARRAY)
                            {
                                (*heap_at(vm, ih)).elem_kind = OBJ_INSTANCE;
                                (*heap_at(vm, ih)).elem_cls = vm_dup_str(leaf_cls);
                                if (!(*heap_at(vm, ih)).elem_cls)
                                {
                                    free(leaf_cls);
                                    fprintf(stderr, "csgv: out of memory\n");
                                    return exec_fail_dbg(vm, __LINE__);
                                }
                            }
                            (*heap_at(vm, ih)).refs =
                                malloc((size_t)(sz[2] > 0 ? sz[2] : 1) *
                                       sizeof(int32_t));
                            if (!(*heap_at(vm, ih)).refs)
                            {
                                free(leaf_cls);
                                fprintf(stderr, "csgv: out of memory\n");
                                return exec_fail_dbg(vm, __LINE__);
                            }
                            for (int32_t k = 0; k < sz[2]; k++)
                                (*heap_at(vm, ih)).refs[k] = -1;
                        }
                        else if (leaf_kind == OBJ_LONG_ARRAY)
                        {
                            (*heap_at(vm, ih)).longs =
                                calloc((size_t)(sz[2] > 0 ? sz[2] : 1),
                                       sizeof(int64_t));
                            if (!(*heap_at(vm, ih)).longs)
                            {
                                free(leaf_cls);
                                fprintf(stderr, "csgv: out of memory\n");
                                return exec_fail_dbg(vm, __LINE__);
                            }
                        }
                        else if (leaf_kind == OBJ_FLOAT_ARRAY)
                        {
                            (*heap_at(vm, ih)).floats =
                                calloc((size_t)(sz[2] > 0 ? sz[2] : 1),
                                       sizeof(float));
                            if (!(*heap_at(vm, ih)).floats)
                            {
                                free(leaf_cls);
                                fprintf(stderr, "csgv: out of memory\n");
                                return exec_fail_dbg(vm, __LINE__);
                            }
                        }
                        else if (leaf_kind == OBJ_DOUBLE_ARRAY)
                        {
                            (*heap_at(vm, ih)).doubles =
                                calloc((size_t)(sz[2] > 0 ? sz[2] : 1),
                                       sizeof(double));
                            if (!(*heap_at(vm, ih)).doubles)
                            {
                                free(leaf_cls);
                                fprintf(stderr, "csgv: out of memory\n");
                                return exec_fail_dbg(vm, __LINE__);
                            }
                        }
                        else
                        {
                            (*heap_at(vm, ih)).ints =
                                calloc((size_t)(sz[2] > 0 ? sz[2] : 1),
                                       sizeof(int32_t));
                            if (!(*heap_at(vm, ih)).ints)
                            {
                                free(leaf_cls);
                                fprintf(stderr, "csgv: out of memory\n");
                                return exec_fail_dbg(vm, __LINE__);
                            }
                        }
                        (*heap_at(vm, mh)).refs[j] = ih;
                    }
                }
                (*heap_at(vm, outer_h)).refs[i] = mh;
            }
            free(leaf_cls);
            f->sp -= (int)dimensions;
            f->stack[f->sp++] = v_ref(outer_h);
            break;
        }
        case 0xbd:
        { /* anewarray：String 或任意引用组件类 */
            if (f->pc + 2 > f->code_len || f->sp < 1 || !f->clazz)
                return exec_fail_dbg(vm, __LINE__);
            uint16_t cls = vm_u2(f->code + f->pc);
            f->pc += 2;
            const char *cls_name = NULL;
            if (cls > 0 && cls < f->clazz->cp_count && f->clazz->cp[cls].tag == 7)
            {
                cls_name = cf_utf8(f->clazz, f->clazz->cp[cls].u.class_ref.name_index);
            }
            if (!cls_name || !cls_name[0])
            {
                fprintf(stderr, "csgv: unsupported array class %s\n",
                        cls_name ? cls_name : "?");
                return exec_fail_dbg(vm, __LINE__);
            }
            int32_t len;
            if (value_as_int(&f->stack[f->sp - 1], &len))
                return exec_fail_dbg(vm, __LINE__);
            if (len < 0)
            {
                fprintf(stderr, "csgv: negative array size: %d\n", len);
                return exec_fail_dbg(vm, __LINE__);
            }
            int is_string = strcmp(cls_name, "java/lang/String") == 0;
            int h = vm->heap_alloc(vm, is_string ? OBJ_STRING_ARRAY : OBJ_REF_ARRAY);
            if (h < 0)
                return exec_fail_dbg(vm, __LINE__);
            (*heap_at(vm, h)).length = len;
            if (!is_string)
            {
                (*heap_at(vm, h)).elem_kind = cls_name[0] == '[' ? OBJ_REF_ARRAY : OBJ_INSTANCE;
                (*heap_at(vm, h)).elem_cls = vm_dup_str(cls_name);
                if (!(*heap_at(vm, h)).elem_cls)
                {
                    fprintf(stderr, "csgv: out of memory\n");
                    return exec_fail_dbg(vm, __LINE__);
                }
            }
            (*heap_at(vm, h)).refs = malloc((size_t)(len > 0 ? len : 1) * sizeof(int32_t));
            if (!(*heap_at(vm, h)).refs)
            {
                fprintf(stderr, "csgv: out of memory\n");
                return exec_fail_dbg(vm, __LINE__);
            }
            for (int32_t i = 0; i < len; i++)
                (*heap_at(vm, h)).refs[i] = -1;
            f->sp--;
            f->stack[f->sp++] = v_ref(h);
            break;
        }
        case 0xbe:
        { /* arraylength */
            if (f->sp < 1)
                return exec_fail_dbg(vm, __LINE__);
            Value av = f->stack[f->sp - 1];
            if (av.kind == VAL_NULL)
            {
                if (vm->throw_exception(vm, vm->alloc_exception(vm, "java/lang/NullPointerException"), at) != 0)
                    return exec_fail_dbg(vm, __LINE__);
                break;
            }
            Obj *o = heap_get(vm, av.data);
            if (!o || (!obj_is_prim_array(o->kind) && !obj_is_ref_array(o->kind)))
            {
                fprintf(stderr, "csgv: arraylength on non-array value\n");
                return exec_fail_dbg(vm, __LINE__);
            }
            f->stack[f->sp - 1] = v_int(o->length);
            break;
        }
        case 0xc6: /* ifnull */
        case 0xc7:
        { /* ifnonnull */
            if (f->pc + 2 > f->code_len)
                return exec_fail_dbg(vm, __LINE__);
            int16_t offset = (int16_t)vm_u2(f->code + f->pc);
            f->pc += 2;
            if (f->sp < 1)
                return exec_fail_dbg(vm, __LINE__);
            Value v = f->stack[--f->sp];
            int is_null = (v.kind == VAL_NULL);
            if ((op == 0xc6 && is_null) || (op == 0xc7 && !is_null))
            {
                int32_t target = (int32_t)at + offset;
                if (target < 0 || (uint32_t)target >= f->code_len)
                    return exec_fail_dbg(vm, __LINE__);
                f->pc = (uint32_t)target;
            }
            break;
        }
        case 0xc2:
        { /* monitorenter */
            if (f->sp < 1)
                return exec_fail_dbg(vm, __LINE__);
            Value v = f->stack[--f->sp];
            if (monitor_enter_ref(vm, v, at) != 0)
                return exec_fail_dbg(vm, __LINE__);
            break;
        }
        case 0xc3:
        { /* monitorexit */
            if (f->sp < 1)
                return exec_fail_dbg(vm, __LINE__);
            Value v = f->stack[--f->sp];
            if (monitor_exit_ref(vm, v, at) != 0)
                return exec_fail_dbg(vm, __LINE__);
            break;
        }
        case 0xc0:
        { /* checkcast */
            if (f->pc + 2 > f->code_len || f->sp < 1 || !f->clazz)
                return exec_fail_dbg(vm, __LINE__);
            uint16_t idx = vm_u2(f->code + f->pc);
            f->pc += 2;
            Value *top = &f->stack[f->sp - 1];
            if (top->kind == VAL_NULL)
                break;
            CpClassRes *_tcr = (f->owner && &f->owner->cf == f->clazz)
                                   ? cp_class_slot(f->owner, idx)
                                   : NULL;
            LoadedClass *_tcl = _tcr ? _tcr->lc : NULL;
            const char *target = _tcl ? _tcl->name : cp_class_utf8(f->clazz, idx);
            if (!target)
            {
                fprintf(stderr, "csgv: bad checkcast constant\n");
                return exec_fail_dbg(vm, __LINE__);
            }
            if (!_tcl && target[0] != '[' && !(_tcr && _tcr->lc_miss))
            {
                _tcl = vm->loader->load(vm->loader, target);
                if (_tcl)
                {
                    if (_tcr)
                        _tcr->lc = _tcl;
                }
                else if (_tcr)
                    _tcr->lc_miss = 1;
            }
            if (!value_instanceof_ic(vm, top, target, _tcl, _tcr))
            {
                if (vm->throw_exception(vm, vm->alloc_exception(vm, "java/lang/ClassCastException"), at) != 0)
                    return exec_fail_dbg(vm, __LINE__);
                break;
            }
            break;
        }
        case 0xbf:
        { /* athrow */
            if (f->sp < 1)
                return exec_fail_dbg(vm, __LINE__);
            Value exc = f->stack[--f->sp];
            if (exc.kind != VAL_REF && exc.kind != VAL_NULL)
                return exec_fail_dbg(vm, __LINE__);
            {
                int _tr = vm->throw_exception(vm, exc, at);
                if (_tr != 0)
                    return exec_fail_dbg(vm, __LINE__);
            }
            break;
        }
        case 0xc1:
        { /* instanceof */
            if (f->pc + 2 > f->code_len || f->sp < 1 || !f->clazz)
                return exec_fail_dbg(vm, __LINE__);
            uint16_t idx = vm_u2(f->code + f->pc);
            f->pc += 2;
            Value val = f->stack[--f->sp];
            CpClassRes *_tcr = (f->owner && &f->owner->cf == f->clazz)
                                   ? cp_class_slot(f->owner, idx)
                                   : NULL;
            LoadedClass *_tcl = _tcr ? _tcr->lc : NULL;
            const char *target = _tcl ? _tcl->name : cp_class_utf8(f->clazz, idx);
            if (!target)
            {
                fprintf(stderr, "csgv: bad instanceof constant\n");
                return exec_fail_dbg(vm, __LINE__);
            }
            if (val.kind != VAL_NULL && !_tcl && target[0] != '[' && !(_tcr && _tcr->lc_miss))
            {
                _tcl = vm->loader->load(vm->loader, target);
                if (_tcl)
                {
                    if (_tcr)
                        _tcr->lc = _tcl;
                }
                else if (_tcr)
                    _tcr->lc_miss = 1;
            }
            int yes = value_instanceof_ic(vm, &val, target, _tcl, _tcr);
            f->stack[f->sp++] = v_int(yes ? 1 : 0);
            break;
        }
        default:
            fprintf(stderr, "csgv: unsupported opcode 0x%02x at %u\n", op, at);
            return exec_fail_dbg(vm, __LINE__);
        }
    }
}
