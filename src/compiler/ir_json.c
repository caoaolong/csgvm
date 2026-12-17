/* IR 树 -> JSON。
   第三方库：cJSON v1.7.18（third_party/cJSON，MIT 许可证）。
   枚举一律输出可读名称，运算符直接输出符号，便于阅读与 diff。 */
#include "ir_json.h"
#include "cJSON.h"

static const char *safe(const char *s) { return s ? s : ""; }

static const char *type_name(IrType t) {
    switch (t) {
        case TY_VOID:         return "void";
        case TY_INT:          return "int";
        case TY_LONG:         return "long";
        case TY_LONG_ARRAY:   return "long[]";
        case TY_FLOAT:        return "float";
        case TY_FLOAT_ARRAY:  return "float[]";
        case TY_DOUBLE:       return "double";
        case TY_DOUBLE_ARRAY: return "double[]";
        case TY_STRING:       return "String";
        case TY_STRING_ARRAY: return "String[]";
        case TY_INT_ARRAY:    return "int[]";
        case TY_BYTE:         return "byte";
        case TY_CHAR:         return "char";
        case TY_SHORT:        return "short";
        case TY_BYTE_ARRAY:   return "byte[]";
        case TY_CHAR_ARRAY:   return "char[]";
        case TY_SHORT_ARRAY:  return "short[]";
        case TY_INT_ARRAY2:   return "int[][]";
        case TY_BYTE_ARRAY2:  return "byte[][]";
        case TY_CHAR_ARRAY2:  return "char[][]";
        case TY_SHORT_ARRAY2: return "short[][]";
        case TY_STRING_ARRAY2: return "String[][]";
        case TY_LONG_ARRAY2:  return "long[][]";
        case TY_FLOAT_ARRAY2: return "float[][]";
        case TY_DOUBLE_ARRAY2: return "double[][]";
        case TY_INT_ARRAY3:   return "int[][][]";
        case TY_BYTE_ARRAY3:  return "byte[][][]";
        case TY_CHAR_ARRAY3:  return "char[][][]";
        case TY_SHORT_ARRAY3: return "short[][][]";
        case TY_STRING_ARRAY3: return "String[][][]";
        case TY_LONG_ARRAY3:  return "long[][][]";
        case TY_FLOAT_ARRAY3: return "float[][][]";
        case TY_DOUBLE_ARRAY3: return "double[][][]";
        case TY_REF_ARRAY:    return "Object[]";
        case TY_REF_ARRAY2:   return "Object[][]";
        case TY_REF_ARRAY3:   return "Object[][][]";
        case TY_BOOL:         return "boolean";
        case TY_OBJECT:       return "Object";
        default:              return "unknown";
    }
}

static const char *access_name(int access) {
    switch (access) {
        case IR_ACCESS_PUBLIC:    return "public";
        case IR_ACCESS_PROTECTED: return "protected";
        case IR_ACCESS_PRIVATE:   return "private";
        default:                  return "package";
    }
}

static const char *expr_kind_name(IrExprKind k) {
    switch (k) {
        case EX_INT:          return "EX_INT";
        case EX_LONG:         return "EX_LONG";
        case EX_FLOAT:        return "EX_FLOAT";
        case EX_DOUBLE:       return "EX_DOUBLE";
        case EX_STRING:       return "EX_STRING";
        case EX_LOCAL:        return "EX_LOCAL";
        case EX_LAMBDA:       return "EX_LAMBDA";
        case EX_BIN:          return "EX_BIN";
        case EX_NEG:          return "EX_NEG";
        case EX_BITNOT:       return "EX_BITNOT";
        case EX_CMP:          return "EX_CMP";
        case EX_CALL:         return "EX_CALL";
        case EX_BOOL:         return "EX_BOOL";
        case EX_NOT:          return "EX_NOT";
        case EX_LOGIC:        return "EX_LOGIC";
        case EX_COND:         return "EX_COND";
        case EX_INCDEC:       return "EX_INCDEC";
        case EX_NEW_ARRAY:    return "EX_NEW_ARRAY";
        case EX_ARRAY_LOAD:   return "EX_ARRAY_LOAD";
        case EX_ARRAY_LENGTH: return "EX_ARRAY_LENGTH";
        case EX_STATIC:       return "EX_STATIC";
        case EX_NEW:          return "EX_NEW";
        case EX_FIELD:        return "EX_FIELD";
        case EX_INSTANCEOF:   return "EX_INSTANCEOF";
        case EX_CAST:         return "EX_CAST";
        case EX_NULL:         return "EX_NULL";
        case EX_CLASS_LIT:    return "EX_CLASS_LIT";
        case EX_CONCAT:       return "EX_CONCAT";
        default:              return "UNKNOWN";
    }
}

static const char *stmt_kind_name(IrStmtKind k) {
    switch (k) {
        case ST_RETURN:       return "ST_RETURN";
        case ST_PRINT:        return "ST_PRINT";
        case ST_DECL:         return "ST_DECL";
        case ST_ASSIGN:       return "ST_ASSIGN";
        case ST_IF:           return "ST_IF";
        case ST_WHILE:        return "ST_WHILE";
        case ST_BLOCK:        return "ST_BLOCK";
        case ST_EXPR:         return "ST_EXPR";
        case ST_ARRAY_STORE:  return "ST_ARRAY_STORE";
        case ST_STATIC_STORE: return "ST_STATIC_STORE";
        case ST_FIELD_STORE:  return "ST_FIELD_STORE";
        case ST_CTOR_CALL:    return "ST_CTOR_CALL";
        case ST_SWITCH:       return "ST_SWITCH";
        case ST_BREAK:        return "ST_BREAK";
        case ST_DO:           return "ST_DO";
        case ST_FOR:          return "ST_FOR";
        case ST_LABEL:        return "ST_LABEL";
        case ST_CONTINUE:     return "ST_CONTINUE";
        case ST_TRY:          return "ST_TRY";
        case ST_THROW:        return "ST_THROW";
        case ST_MONITORENTER: return "ST_MONITORENTER";
        case ST_MONITOREXIT:  return "ST_MONITOREXIT";
        default:              return "UNKNOWN";
    }
}

static const char *bin_op_name(IrBinOp op) {
    switch (op) {
        case OP_ADD: return "+";
        case OP_SUB: return "-";
        case OP_MUL: return "*";
        case OP_DIV: return "/";
        case OP_REM: return "%";
        case OP_AND: return "&";
        case OP_OR: return "|";
        case OP_XOR: return "^";
        case OP_SHL: return "<<";
        case OP_SHR: return ">>";
        case OP_USHR: return ">>>";
        default:     return "?";
    }
}

static const char *cmp_op_name(IrCmpOp op) {
    switch (op) {
        case CMP_LT: return "<";
        case CMP_LE: return "<=";
        case CMP_GT: return ">";
        case CMP_GE: return ">=";
        case CMP_EQ: return "==";
        case CMP_NE: return "!=";
        default:     return "?";
    }
}

static const char *logic_op_name(IrLogicOp op) {
    switch (op) {
        case LOGI_AND: return "&&";
        case LOGI_OR:  return "||";
        default:       return "?";
    }
}

static cJSON *expr_to_json(const IrExpr *e);
static cJSON *stmt_to_json(const IrStmt *s);
static cJSON *block_to_json(const IrBlock *b);

static void add_item(cJSON *o, const char *key, cJSON *j) {
    cJSON_AddItemToObject(o, key, j ? j : cJSON_CreateNull());
}

static void push_item(cJSON *arr, cJSON *j) {
    cJSON_AddItemToArray(arr, j ? j : cJSON_CreateNull());
}

static void add_expr(cJSON *o, const char *key, const IrExpr *e) {
    add_item(o, key, e ? expr_to_json(e) : NULL);
}

static cJSON *expr_to_json(const IrExpr *e) {
    cJSON *o = cJSON_CreateObject();
    if (!o) return NULL;
    cJSON_AddStringToObject(o, "kind", expr_kind_name(e->kind));
    switch (e->kind) {
        case EX_INT:
            cJSON_AddNumberToObject(o, "value", (double)e->u.int_value);
            break;
        case EX_LONG:
            cJSON_AddNumberToObject(o, "value", (double)e->u.long_value);
            break;
        case EX_FLOAT:
            cJSON_AddNumberToObject(o, "value", (double)e->u.float_value);
            break;
        case EX_DOUBLE:
            cJSON_AddNumberToObject(o, "value", e->u.double_value);
            break;
        case EX_BOOL:
            cJSON_AddBoolToObject(o, "value", e->u.int_value != 0);
            break;
        case EX_STRING:
            cJSON_AddStringToObject(o, "value", safe(e->u.string));
            break;
        case EX_CLASS_LIT:
            cJSON_AddStringToObject(o, "binary_name", safe(e->u.string));
            break;
        case EX_LOCAL:
            cJSON_AddNumberToObject(o, "slot", e->u.slot);
            cJSON_AddStringToObject(o, "type", type_name(e->local_type));
            break;
        case EX_BIN:
            cJSON_AddStringToObject(o, "op", bin_op_name(e->u.bin.op));
            add_expr(o, "lhs", e->u.bin.lhs);
            add_expr(o, "rhs", e->u.bin.rhs);
            break;
        case EX_CMP:
            cJSON_AddStringToObject(o, "op", cmp_op_name(e->u.cmp.op));
            add_expr(o, "lhs", e->u.cmp.lhs);
            add_expr(o, "rhs", e->u.cmp.rhs);
            break;
        case EX_LOGIC:
            cJSON_AddStringToObject(o, "op", logic_op_name(e->u.logic.op));
            add_expr(o, "lhs", e->u.logic.lhs);
            add_expr(o, "rhs", e->u.logic.rhs);
            break;
        case EX_COND:
            cJSON_AddStringToObject(o, "type", type_name(e->u.cond.type));
            add_expr(o, "cond", e->u.cond.cond);
            add_expr(o, "then_expr", e->u.cond.then_expr);
            add_expr(o, "else_expr", e->u.cond.else_expr);
            break;
        case EX_INCDEC:
            cJSON_AddStringToObject(o, "var_type", type_name(e->u.incdec.var_type));
            cJSON_AddStringToObject(o, "update_type", type_name(e->u.incdec.update_type));
            cJSON_AddNumberToObject(o, "delta", e->u.incdec.delta);
            cJSON_AddBoolToObject(o, "prefix", e->u.incdec.prefix);
            add_expr(o, "target", e->u.incdec.target);
            break;
        case EX_NEG:
        case EX_BITNOT:
        case EX_NOT:
        case EX_ARRAY_LENGTH:
            add_expr(o, "operand", e->u.operand);
            break;
        case EX_CALL: {
            if (e->u.call.owner) {
                cJSON_AddStringToObject(o, "owner", e->u.call.owner);
            }
            if (e->u.call.receiver) {
                add_expr(o, "receiver", e->u.call.receiver);
            }
            cJSON_AddStringToObject(o, "name", safe(e->u.call.name));
            if (e->u.call.desc) {
                cJSON_AddStringToObject(o, "desc", e->u.call.desc);
            }
            cJSON_AddStringToObject(o, "invoke",
                                    e->u.call.invoke_kind == IR_CALL_STATIC
                                        ? "static"
                                        : e->u.call.invoke_kind == IR_CALL_SPECIAL
                                              ? "special"
                                              : e->u.call.invoke_kind ==
                                                        IR_CALL_INTERFACE
                                                    ? "interface"
                                                    : "virtual");
            /* 接口 owner：常量池项是 InterfaceMethodref 而不是 Methodref */
            if (e->u.call.owner_iface) {
                cJSON_AddBoolToObject(o, "owner_iface", 1);
            }
            cJSON *args = cJSON_CreateArray();
            for (int i = 0; i < e->u.call.arg_count; i++) {
                IrExpr *arg = e->u.call.args ? e->u.call.args[i] : NULL;
                push_item(args, arg ? expr_to_json(arg) : NULL);
            }
            cJSON_AddItemToObject(o, "args", args);
            break;
        }
        case EX_NEW_ARRAY:
            cJSON_AddStringToObject(o, "elem_type",
                                    type_name(e->u.new_array.elem_type));
            add_expr(o, "size", e->u.new_array.size);
            break;
        case EX_ARRAY_LOAD:
            add_expr(o, "array", e->u.at.array);
            add_expr(o, "index", e->u.at.index);
            break;
        case EX_STATIC:
            cJSON_AddStringToObject(o, "name", safe(e->u.field.name));
            cJSON_AddStringToObject(o, "type", type_name(e->u.field.type));
            break;
        case EX_NEW: {
            cJSON_AddStringToObject(o, "class", safe(e->u.new_object.cls));
            if (e->u.new_object.desc) {
                cJSON_AddStringToObject(o, "ctor", e->u.new_object.desc);
            }
            cJSON *args = cJSON_CreateArray();
            for (int i = 0; i < e->u.new_object.arg_count; i++) {
                IrExpr *arg = e->u.new_object.args ? e->u.new_object.args[i] : NULL;
                push_item(args, arg ? expr_to_json(arg) : NULL);
            }
            cJSON_AddItemToObject(o, "args", args);
            break;
        }
        case EX_FIELD:
            add_expr(o, "object", e->u.field.object);
            cJSON_AddStringToObject(o, "name", safe(e->u.field.name));
            cJSON_AddStringToObject(o, "type", type_name(e->u.field.type));
            break;
        case EX_INSTANCEOF:
        case EX_CAST:
            add_expr(o, "operand", e->u.typeop.operand);
            cJSON_AddStringToObject(o, "type_name", safe(e->u.typeop.type_name));
            break;
        case EX_NULL:
            break;
        default:
            break;
    }
    return o;
}

static cJSON *block_to_json(const IrBlock *b) {
    cJSON *arr = cJSON_CreateArray();
    if (!arr || !b) return arr;
    for (int i = 0; i < b->count && b->items; i++) {
        push_item(arr, stmt_to_json(&b->items[i]));
    }
    return arr;
}

static cJSON *stmt_to_json(const IrStmt *s) {
    cJSON *o = cJSON_CreateObject();
    if (!o) return NULL;
    cJSON_AddStringToObject(o, "kind", stmt_kind_name(s->kind));
    cJSON_AddNumberToObject(o, "line", s->line);
    cJSON_AddNumberToObject(o, "col", s->col);
    switch (s->kind) {
        case ST_PRINT:
        case ST_RETURN:
        case ST_EXPR:
            add_expr(o, "expr", s->expr);
            break;
        case ST_DECL:
        case ST_ASSIGN:
            cJSON_AddNumberToObject(o, "slot", s->slot);
            cJSON_AddStringToObject(o, "type", type_name(s->type));
            add_expr(o, "expr", s->expr);
            break;
        case ST_IF:
            add_expr(o, "cond", s->expr);
            add_item(o, "then", block_to_json(&s->then_block));
            add_item(o, "else", block_to_json(&s->else_block));
            break;
        case ST_WHILE:
            add_expr(o, "cond", s->expr);
            add_item(o, "body", block_to_json(&s->then_block));
            break;
        case ST_BLOCK:
            add_item(o, "body", block_to_json(&s->then_block));
            break;
        case ST_STATIC_STORE:
            cJSON_AddStringToObject(o, "name", safe(s->field_name));
            cJSON_AddStringToObject(o, "type", type_name(s->type));
            add_expr(o, "expr", s->expr);
            break;
        case ST_ARRAY_STORE:
            cJSON_AddStringToObject(o, "type", type_name(s->type));
            add_expr(o, "array", s->array);
            add_expr(o, "index", s->index);
            add_expr(o, "value", s->expr);
            break;
        case ST_FIELD_STORE:
            add_expr(o, "object", s->object);
            cJSON_AddStringToObject(o, "name", safe(s->field_name));
            cJSON_AddStringToObject(o, "type", type_name(s->type));
            add_expr(o, "expr", s->expr);
            break;
        case ST_BREAK:
            if (s->label) cJSON_AddStringToObject(o, "label", s->label);
            break;
        case ST_CONTINUE:
            if (s->label) cJSON_AddStringToObject(o, "label", s->label);
            break;
        case ST_DO:
            add_item(o, "body", block_to_json(&s->then_block));
            add_expr(o, "cond", s->expr);
            break;
        case ST_FOR:
            add_item(o, "init", block_to_json(&s->for_init_block));
            add_expr(o, "cond", s->for_cond);
            add_item(o, "body", block_to_json(&s->then_block));
            add_item(o, "update", block_to_json(&s->for_update_block));
            break;
        case ST_LABEL:
            if (s->label) cJSON_AddStringToObject(o, "label", s->label);
            add_item(o, "body", block_to_json(&s->then_block));
            break;
        case ST_THROW:
        case ST_MONITORENTER:
        case ST_MONITOREXIT:
            add_expr(o, "expr", s->expr);
            break;
        case ST_TRY: {
            add_item(o, "body", block_to_json(&s->then_block));
            cJSON *cs = cJSON_CreateArray();
            for (int i = 0; i < s->catch_count; i++) {
                cJSON *co = cJSON_CreateObject();
                cJSON *ts = cJSON_CreateArray();
                for (int j = 0; j < s->catches[i].type_count; j++)
                    push_item(ts, cJSON_CreateString(safe(s->catches[i].type_names[j])));
                cJSON_AddItemToObject(co, "types", ts);
                cJSON_AddNumberToObject(co, "slot", s->catches[i].slot);
                cJSON_AddItemToObject(co, "body", block_to_json(&s->catches[i].body));
                push_item(cs, co);
            }
            cJSON_AddItemToObject(o, "catches", cs);
            if (s->has_finally)
                cJSON_AddItemToObject(o, "finally", block_to_json(&s->finally_block));
            break;
        }
        case ST_SWITCH: {
            add_expr(o, "selector", s->expr);
            cJSON *cases = cJSON_CreateArray();
            for (int i = 0; i < s->case_count; i++) {
                cJSON *c = cJSON_CreateObject();
                if (s->cases[i].is_default) {
                    cJSON_AddBoolToObject(c, "default", 1);
                } else {
                    cJSON_AddNumberToObject(c, "value", s->cases[i].value);
                }
                cJSON_AddItemToObject(c, "body", block_to_json(&s->cases[i].body));
                push_item(cases, c);
            }
            cJSON_AddItemToObject(o, "cases", cases);
            break;
        }
        case ST_CTOR_CALL: {
            cJSON_AddStringToObject(o, "owner", safe(s->ctor_owner));
            if (s->ctor_desc) {
                cJSON_AddStringToObject(o, "ctor", s->ctor_desc);
            }
            cJSON *args = cJSON_CreateArray();
            for (int i = 0; i < s->arg_count; i++) {
                push_item(args, s->args && s->args[i] ? expr_to_json(s->args[i]) : NULL);
            }
            cJSON_AddItemToObject(o, "args", args);
            break;
        }
        default:
            break;
    }
    return o;
}

static cJSON *method_to_json(const IrMethod *m) {
    cJSON *o = cJSON_CreateObject();
    if (!o) return NULL;
    cJSON_AddStringToObject(o, "name", safe(m->name));
    cJSON_AddNumberToObject(o, "line", m->line);
    cJSON_AddNumberToObject(o, "col", m->col);
    cJSON_AddStringToObject(o, "return_type", type_name(m->return_type));
    cJSON_AddBoolToObject(o, "is_static", m->is_static ? 1 : 0);
    if (m->is_abstract) cJSON_AddBoolToObject(o, "is_abstract", 1);
    cJSON_AddStringToObject(o, "access", access_name(m->access));

    cJSON *params = cJSON_CreateArray();
    for (int i = 0; i < m->param_count && m->params; i++) {
        cJSON *p = cJSON_CreateObject();
        int param_slot = m->locals.base + i + (m->is_static ? 0 : 1);
        cJSON_AddNumberToObject(p, "slot", param_slot);
        cJSON_AddStringToObject(p, "name", safe(m->params[i].name));
        cJSON_AddStringToObject(p, "type", type_name(m->params[i].type));
        push_item(params, p);
    }
    cJSON_AddItemToObject(o, "params", params);
    if (m->throws_count > 0) {
        cJSON *ts = cJSON_CreateArray();
        for (int i = 0; i < m->throws_count; i++)
            push_item(ts, cJSON_CreateString(safe(m->throws_names[i])));
        cJSON_AddItemToObject(o, "throws", ts);
    }

    cJSON *locals = cJSON_CreateObject();
    cJSON_AddNumberToObject(locals, "base", m->locals.base);
    cJSON_AddNumberToObject(locals, "count", m->locals.count);
    cJSON_AddNumberToObject(locals, "max_count", m->locals.max_count);
    cJSON *vars = cJSON_CreateArray();
    for (int i = 0; i < m->locals.max_count; i++) {
        if (!m->locals.names || !m->locals.names[i]) continue;
        cJSON *v = cJSON_CreateObject();
        cJSON_AddNumberToObject(v, "slot", m->locals.base + i);
        cJSON_AddStringToObject(v, "name", m->locals.names[i]);
        cJSON_AddStringToObject(v, "type",
                                type_name(m->locals.types ? m->locals.types[i] : TY_VOID));
        push_item(vars, v);
    }
    cJSON_AddItemToObject(locals, "vars", vars);
    cJSON_AddItemToObject(o, "locals", locals);

    cJSON *stmts = cJSON_CreateArray();
    for (int i = 0; i < m->stmt_count && m->stmts; i++) {
        push_item(stmts, stmt_to_json(&m->stmts[i]));
    }
    cJSON_AddItemToObject(o, "stmts", stmts);
    return o;
}

char *ir_to_json(const IrProgram *program) {
    if (!program) return NULL;
    cJSON *root = cJSON_CreateObject();
    if (!root) return NULL;
    cJSON_AddStringToObject(root, "class_name", safe(program->class_name));
    cJSON_AddStringToObject(root, "super", safe(program->super_name));
    if (program->is_interface) cJSON_AddBoolToObject(root, "is_interface", 1);
    if (program->is_abstract) cJSON_AddBoolToObject(root, "is_abstract", 1);
    cJSON *ifaces = cJSON_CreateArray();
    for (int i = 0; i < program->iface_count && program->ifaces; i++) {
        push_item(ifaces, cJSON_CreateString(program->ifaces[i]));
    }
    cJSON_AddItemToObject(root, "interfaces", ifaces);
    cJSON_AddStringToObject(root, "src_name", safe(program->src_name));
    cJSON *fields = cJSON_CreateArray();
    for (int i = 0; i < program->field_count && program->fields; i++) {
        cJSON *fo = cJSON_CreateObject();
        cJSON_AddStringToObject(fo, "name", safe(program->fields[i].name));
        cJSON_AddStringToObject(fo, "type", type_name(program->fields[i].type));
        cJSON_AddBoolToObject(fo, "is_static", program->fields[i].is_static ? 1 : 0);
        cJSON_AddStringToObject(fo, "access", access_name(program->fields[i].access));
        push_item(fields, fo);
    }
    cJSON_AddItemToObject(root, "fields", fields);
    cJSON_AddNumberToObject(root, "method_count", program->method_count);
    cJSON *methods = cJSON_CreateArray();
    for (int i = 0; i < program->method_count && program->methods; i++) {
        push_item(methods, method_to_json(&program->methods[i]));
    }
    cJSON_AddItemToObject(root, "methods", methods);
    char *text = cJSON_Print(root);
    cJSON_Delete(root);
    return text;
}

void ir_json_free(char *text) {
    if (text) cJSON_free(text);
}
