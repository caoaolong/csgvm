/* AST 树 -> JSON。
   风格对齐 ir_json.c：枚举输出可读名称，运算符输出符号。 */
#include "ast_json.h"
#include "cJSON.h"

static const char *safe(const char *s) { return s ? s : ""; }

static const char *type_name(AstTypeRef t) {
    switch (t.kind) {
        case AST_TY_VOID:         return "void";
        case AST_TY_INT:          return "int";
        case AST_TY_LONG:         return "long";
        case AST_TY_LONG_ARRAY:   return "long[]";
        case AST_TY_FLOAT:        return "float";
        case AST_TY_FLOAT_ARRAY:  return "float[]";
        case AST_TY_DOUBLE:       return "double";
        case AST_TY_DOUBLE_ARRAY: return "double[]";
        case AST_TY_STRING:       return "String";
        case AST_TY_STRING_ARRAY: return "String[]";
        case AST_TY_INT_ARRAY:    return "int[]";
        case AST_TY_BYTE:         return "byte";
        case AST_TY_CHAR:         return "char";
        case AST_TY_SHORT:        return "short";
        case AST_TY_BYTE_ARRAY:   return "byte[]";
        case AST_TY_CHAR_ARRAY:   return "char[]";
        case AST_TY_SHORT_ARRAY:  return "short[]";
        case AST_TY_INT_ARRAY2:   return "int[][]";
        case AST_TY_BYTE_ARRAY2:  return "byte[][]";
        case AST_TY_CHAR_ARRAY2:  return "char[][]";
        case AST_TY_SHORT_ARRAY2: return "short[][]";
        case AST_TY_STRING_ARRAY2: return "String[][]";
        case AST_TY_LONG_ARRAY2:  return "long[][]";
        case AST_TY_FLOAT_ARRAY2: return "float[][]";
        case AST_TY_DOUBLE_ARRAY2: return "double[][]";
        case AST_TY_INT_ARRAY3:   return "int[][][]";
        case AST_TY_BYTE_ARRAY3:  return "byte[][][]";
        case AST_TY_CHAR_ARRAY3:  return "char[][][]";
        case AST_TY_SHORT_ARRAY3: return "short[][][]";
        case AST_TY_STRING_ARRAY3: return "String[][][]";
        case AST_TY_LONG_ARRAY3:  return "long[][][]";
        case AST_TY_FLOAT_ARRAY3: return "float[][][]";
        case AST_TY_DOUBLE_ARRAY3: return "double[][][]";
        case AST_TY_REF_ARRAY:    return t.cls ? t.cls : "Object[]";
        case AST_TY_REF_ARRAY2:   return t.cls ? t.cls : "Object[][]";
        case AST_TY_REF_ARRAY3:   return t.cls ? t.cls : "Object[][][]";
        case AST_TY_BOOL:         return "boolean";
        case AST_TY_BOOL_ARRAY:   return "boolean[]";
        case AST_TY_BOOL_ARRAY2:  return "boolean[][]";
        case AST_TY_BOOL_ARRAY3:  return "boolean[][][]";
        case AST_TY_OBJECT:       return t.cls ? t.cls : "Object";
        default:                  return "unknown";
    }
}

/* 与 AstAccess 对应，便于 --ast/--ir 直接看出访问级别 */
static const char *access_name(int access) {
    switch (access) {
        case AST_ACCESS_PUBLIC:    return "public";
        case AST_ACCESS_PROTECTED: return "protected";
        case AST_ACCESS_PRIVATE:   return "private";
        default:                   return "package";
    }
}

static const char *expr_kind_name(AstExprKind k) {
    switch (k) {
        case AST_EX_INT:          return "AST_EX_INT";
        case AST_EX_LONG:         return "AST_EX_LONG";
        case AST_EX_FLOAT:        return "AST_EX_FLOAT";
        case AST_EX_DOUBLE:       return "AST_EX_DOUBLE";
        case AST_EX_STRING:       return "AST_EX_STRING";
        case AST_EX_LAMBDA:       return "AST_EX_LAMBDA";
        case AST_EX_METHOD_REF:   return "AST_EX_METHOD_REF";
        case AST_EX_NAME:         return "AST_EX_NAME";
        case AST_EX_BIN:          return "AST_EX_BIN";
        case AST_EX_NEG:          return "AST_EX_NEG";
        case AST_EX_BITNOT:       return "AST_EX_BITNOT";
        case AST_EX_CMP:          return "AST_EX_CMP";
        case AST_EX_CALL:         return "AST_EX_CALL";
        case AST_EX_BOOL:         return "AST_EX_BOOL";
        case AST_EX_NOT:          return "AST_EX_NOT";
        case AST_EX_LOGIC:        return "AST_EX_LOGIC";
        case AST_EX_COND:         return "AST_EX_COND";
        case AST_EX_INCDEC:       return "AST_EX_INCDEC";
        case AST_EX_NEW_ARRAY:    return "AST_EX_NEW_ARRAY";
        case AST_EX_ARRAY_LOAD:   return "AST_EX_ARRAY_LOAD";
        case AST_EX_ARRAY_LENGTH: return "AST_EX_ARRAY_LENGTH";
        case AST_EX_NEW_OBJECT:   return "AST_EX_NEW_OBJECT";
        case AST_EX_FIELD:        return "AST_EX_FIELD";
        case AST_EX_SUPER:        return "AST_EX_SUPER";
        case AST_EX_IFACE_SUPER:  return "AST_EX_IFACE_SUPER";
        case AST_EX_INSTANCEOF:   return "AST_EX_INSTANCEOF";
        case AST_EX_CAST:         return "AST_EX_CAST";
        case AST_EX_NULL:         return "AST_EX_NULL";
        case AST_EX_CLASS_LIT:    return "AST_EX_CLASS_LIT";
        case AST_EX_CHAR:         return "AST_EX_CHAR";
        case AST_EX_ARRAY_INIT:   return "AST_EX_ARRAY_INIT";
        case AST_EX_SWITCH:       return "AST_EX_SWITCH";
        case AST_EX_ASSIGN:       return "AST_EX_ASSIGN";
        default:                  return "UNKNOWN";
    }
}

static const char *stmt_kind_name(AstStmtKind k) {
    switch (k) {
        case AST_ST_RETURN:      return "AST_ST_RETURN";
        case AST_ST_PRINT:       return "AST_ST_PRINT";
        case AST_ST_DECL:        return "AST_ST_DECL";
        case AST_ST_ASSIGN:      return "AST_ST_ASSIGN";
        case AST_ST_IF:          return "AST_ST_IF";
        case AST_ST_WHILE:       return "AST_ST_WHILE";
        case AST_ST_FOR:         return "AST_ST_FOR";
        case AST_ST_BLOCK:       return "AST_ST_BLOCK";
        case AST_ST_EXPR:        return "AST_ST_EXPR";
        case AST_ST_ARRAY_STORE: return "AST_ST_ARRAY_STORE";
        case AST_ST_FIELD_STORE: return "AST_ST_FIELD_STORE";
        case AST_ST_CTOR_CALL:   return "AST_ST_CTOR_CALL";
        case AST_ST_SWITCH:      return "AST_ST_SWITCH";
        case AST_ST_BREAK:       return "AST_ST_BREAK";
        case AST_ST_CONTINUE:    return "AST_ST_CONTINUE";
        case AST_ST_DO:          return "AST_ST_DO";
        case AST_ST_LABEL:       return "AST_ST_LABEL";
        case AST_ST_TRY:         return "AST_ST_TRY";
        case AST_ST_THROW:       return "AST_ST_THROW";
        case AST_ST_SYNC:        return "AST_ST_SYNC";
        case AST_ST_YIELD:       return "AST_ST_YIELD";
        case AST_ST_FOREACH:     return "AST_ST_FOREACH";
        case AST_ST_LOCAL_CLASS: return "AST_ST_LOCAL_CLASS";
        default:                 return "UNKNOWN";
    }
}

static const char *bin_op_name(AstBinOp op) {
    switch (op) {
        case AST_OP_ADD: return "+";
        case AST_OP_SUB: return "-";
        case AST_OP_MUL: return "*";
        case AST_OP_DIV: return "/";
        case AST_OP_REM: return "%";
        case AST_OP_AND: return "&";
        case AST_OP_OR: return "|";
        case AST_OP_XOR: return "^";
        case AST_OP_SHL: return "<<";
        case AST_OP_SHR: return ">>";
        case AST_OP_USHR: return ">>>";
        default:         return "?";
    }
}

static const char *cmp_op_name(AstCmpOp op) {
    switch (op) {
        case AST_CMP_LT: return "<";
        case AST_CMP_LE: return "<=";
        case AST_CMP_GT: return ">";
        case AST_CMP_GE: return ">=";
        case AST_CMP_EQ: return "==";
        case AST_CMP_NE: return "!=";
        default:         return "?";
    }
}

static const char *logic_op_name(AstLogicOp op) {
    switch (op) {
        case AST_LOGI_AND: return "&&";
        case AST_LOGI_OR:  return "||";
        default:           return "?";
    }
}

static cJSON *expr_to_json(const AstExpr *e);
static cJSON *stmt_to_json(const AstStmt *s);
static cJSON *block_to_json(const AstBlock *b);

static void add_item(cJSON *o, const char *key, cJSON *j) {
    cJSON_AddItemToObject(o, key, j ? j : cJSON_CreateNull());
}

static void push_item(cJSON *arr, cJSON *j) {
    cJSON_AddItemToArray(arr, j ? j : cJSON_CreateNull());
}

static void add_expr(cJSON *o, const char *key, const AstExpr *e) {
    add_item(o, key, e ? expr_to_json(e) : NULL);
}

static cJSON *expr_to_json(const AstExpr *e) {
    cJSON *o = cJSON_CreateObject();
    if (!o) return NULL;
    cJSON_AddStringToObject(o, "kind", expr_kind_name(e->kind));
    cJSON_AddNumberToObject(o, "line", e->line);
    cJSON_AddNumberToObject(o, "col", e->col);
    cJSON_AddStringToObject(o, "type", type_name(e->ty));
    switch (e->kind) {
        case AST_EX_INT:
        case AST_EX_CHAR:
            cJSON_AddNumberToObject(o, "value", (double)e->u.int_value);
            break;
        case AST_EX_LONG:
            cJSON_AddNumberToObject(o, "value", (double)e->u.long_value);
            break;
        case AST_EX_FLOAT:
            cJSON_AddNumberToObject(o, "value", (double)e->u.float_value);
            break;
        case AST_EX_DOUBLE:
            cJSON_AddNumberToObject(o, "value", e->u.double_value);
            break;
        case AST_EX_BOOL:
            cJSON_AddBoolToObject(o, "value", e->u.int_value != 0);
            break;
        case AST_EX_STRING:
            cJSON_AddStringToObject(o, "value", safe(e->u.string));
            break;
        case AST_EX_NAME:
            cJSON_AddStringToObject(o, "name", safe(e->u.name.name));
            if (e->u.name.is_field) {
                cJSON_AddNumberToObject(o, "is_field", e->u.name.is_field);
            }
            break;
        case AST_EX_BIN:
            cJSON_AddStringToObject(o, "op", bin_op_name(e->u.bin.op));
            add_expr(o, "lhs", e->u.bin.lhs);
            add_expr(o, "rhs", e->u.bin.rhs);
            break;
        case AST_EX_CMP:
            cJSON_AddStringToObject(o, "op", cmp_op_name(e->u.cmp.op));
            add_expr(o, "lhs", e->u.cmp.lhs);
            add_expr(o, "rhs", e->u.cmp.rhs);
            break;
        case AST_EX_LOGIC:
            cJSON_AddStringToObject(o, "op", logic_op_name(e->u.logic.op));
            add_expr(o, "lhs", e->u.logic.lhs);
            add_expr(o, "rhs", e->u.logic.rhs);
            break;
        case AST_EX_COND:
            add_expr(o, "cond", e->u.cond.cond);
            add_expr(o, "then_expr", e->u.cond.then_expr);
            add_expr(o, "else_expr", e->u.cond.else_expr);
            break;
        case AST_EX_INCDEC:
            add_expr(o, "operand", e->u.incdec.operand);
            cJSON_AddNumberToObject(o, "delta", e->u.incdec.delta);
            cJSON_AddBoolToObject(o, "prefix", e->u.incdec.prefix);
            break;
        case AST_EX_NEG:
        case AST_EX_BITNOT:
        case AST_EX_NOT:
        case AST_EX_ARRAY_LENGTH:
            add_expr(o, "operand", e->u.operand);
            break;
        case AST_EX_CALL: {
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
                                    e->u.call.invoke_kind == AST_CALL_STATIC
                                        ? "static"
                                        : e->u.call.invoke_kind == AST_CALL_SPECIAL
                                              ? "special"
                                              : e->u.call.invoke_kind ==
                                                        AST_CALL_INTERFACE
                                                    ? "interface"
                                                    : "virtual");
            cJSON *args = cJSON_CreateArray();
            for (int i = 0; i < e->u.call.arg_count; i++) {
                AstExpr *arg = e->u.call.args ? e->u.call.args[i] : NULL;
                push_item(args, arg ? expr_to_json(arg) : NULL);
            }
            cJSON_AddItemToObject(o, "args", args);
            break;
        }
        case AST_EX_IFACE_SUPER:
            cJSON_AddStringToObject(o, "iface", safe(e->u.iface_super));
            break;
        case AST_EX_NEW_ARRAY:
            cJSON_AddStringToObject(o, "elem_type",
                                    type_name(e->u.new_array.elem_type));
            add_expr(o, "size", e->u.new_array.size);
            add_expr(o, "size2", e->u.new_array.size2);
            add_expr(o, "size3", e->u.new_array.size3);
            if (e->u.new_array.init)
                add_expr(o, "init", e->u.new_array.init);
            cJSON_AddNumberToObject(o, "dims", e->u.new_array.dims);
            break;
        case AST_EX_ARRAY_INIT: {
            cJSON *items = cJSON_CreateArray();
            for (int i = 0; i < e->u.array_init.count; i++) {
                AstExpr *it = e->u.array_init.items ? e->u.array_init.items[i] : NULL;
                push_item(items, it ? expr_to_json(it) : NULL);
            }
            cJSON_AddItemToObject(o, "items", items);
            break;
        }
        case AST_EX_SWITCH:
            add_item(o, "switch", e->u.switch_expr.stmt
                                      ? stmt_to_json(e->u.switch_expr.stmt)
                                      : NULL);
            break;
        case AST_EX_ASSIGN:
            add_expr(o, "lhs", e->u.assign.lhs);
            add_expr(o, "rhs", e->u.assign.rhs);
            cJSON_AddBoolToObject(o, "compound", e->u.assign.compound);
            if (e->u.assign.compound)
                cJSON_AddStringToObject(o, "op", bin_op_name(e->u.assign.op));
            break;
        case AST_EX_ARRAY_LOAD:
            add_expr(o, "array", e->u.at.array);
            add_expr(o, "index", e->u.at.index);
            break;
        case AST_EX_NEW_OBJECT: {
            cJSON_AddStringToObject(o, "class", safe(e->u.new_object.cls));
            if (e->u.new_object.desc) {
                cJSON_AddStringToObject(o, "ctor", e->u.new_object.desc);
            }
            if (e->u.new_object.qualifier)
                add_expr(o, "qualifier", e->u.new_object.qualifier);
            if (e->u.new_object.is_anonymous)
                cJSON_AddBoolToObject(o, "anonymous", 1);
            cJSON *args = cJSON_CreateArray();
            for (int i = 0; i < e->u.new_object.arg_count; i++) {
                AstExpr *arg = e->u.new_object.args ? e->u.new_object.args[i] : NULL;
                push_item(args, arg ? expr_to_json(arg) : NULL);
            }
            cJSON_AddItemToObject(o, "args", args);
            break;
        }
        case AST_EX_FIELD:
            add_expr(o, "object", e->u.field.object);
            cJSON_AddStringToObject(o, "name", safe(e->u.field.name));
            if (e->u.field.is_static) {
                cJSON_AddBoolToObject(o, "static", 1);
                cJSON_AddStringToObject(o, "owner", safe(e->u.field.decl_owner));
            }
            break;
        case AST_EX_INSTANCEOF:
        case AST_EX_CAST:
            add_expr(o, "operand", e->u.typeop.operand);
            cJSON_AddStringToObject(o, "type_name", safe(e->u.typeop.type_name));
            if (e->kind == AST_EX_INSTANCEOF && e->u.typeop.pattern_name)
                cJSON_AddStringToObject(o, "pattern", e->u.typeop.pattern_name);
            break;
        case AST_EX_NULL:
            break;
        case AST_EX_CLASS_LIT:
            cJSON_AddStringToObject(o, "binary_name", safe(e->u.class_lit.binary_name));
            break;
        default:
            break;
    }
    return o;
}

static cJSON *block_to_json(const AstBlock *b) {
    cJSON *arr = cJSON_CreateArray();
    if (!arr || !b) return arr;
    for (int i = 0; i < b->count && b->items; i++) {
        push_item(arr, stmt_to_json(&b->items[i]));
    }
    return arr;
}

static cJSON *stmt_to_json(const AstStmt *s) {
    cJSON *o = cJSON_CreateObject();
    if (!o) return NULL;
    cJSON_AddStringToObject(o, "kind", stmt_kind_name(s->kind));
    cJSON_AddNumberToObject(o, "line", s->line);
    cJSON_AddNumberToObject(o, "col", s->col);
    switch (s->kind) {
        case AST_ST_PRINT:
        case AST_ST_RETURN:
        case AST_ST_EXPR:
            add_expr(o, "expr", s->expr);
            break;
        case AST_ST_DECL:
            cJSON_AddStringToObject(o, "name", safe(s->name));
            cJSON_AddStringToObject(o, "type", type_name(s->type));
            add_expr(o, "expr", s->expr);
            break;
        case AST_ST_ASSIGN:
            cJSON_AddStringToObject(o, "name", safe(s->name));
            add_expr(o, "expr", s->expr);
            break;
        case AST_ST_IF:
            add_expr(o, "cond", s->expr);
            add_item(o, "then", block_to_json(&s->then_block));
            add_item(o, "else", block_to_json(&s->else_block));
            break;
        case AST_ST_WHILE:
            add_expr(o, "cond", s->expr);
            add_item(o, "body", block_to_json(&s->then_block));
            break;
        case AST_ST_BLOCK:
            add_item(o, "body", block_to_json(&s->then_block));
            break;
        case AST_ST_FOR:
            add_item(o, "init", s->for_init ? stmt_to_json(s->for_init) : NULL);
            add_expr(o, "cond", s->for_cond);
            add_item(o, "update", s->for_update ? stmt_to_json(s->for_update) : NULL);
            add_item(o, "body", block_to_json(&s->for_body));
            break;
        case AST_ST_ARRAY_STORE:
            cJSON_AddStringToObject(o, "name", safe(s->name));
            add_expr(o, "index", s->index);
            add_expr(o, "value", s->expr);
            break;
        case AST_ST_FIELD_STORE:
            add_expr(o, "object", s->object);
            cJSON_AddStringToObject(o, "name", safe(s->name));
            add_expr(o, "value", s->expr);
            break;
        case AST_ST_BREAK:
            break;
        case AST_ST_CONTINUE:
            if (s->label) cJSON_AddStringToObject(o, "label", s->label);
            break;
        case AST_ST_DO:
            add_item(o, "body", block_to_json(&s->then_block));
            add_expr(o, "cond", s->expr);
            break;
        case AST_ST_LABEL:
            if (s->label) cJSON_AddStringToObject(o, "label", s->label);
            add_item(o, "stmt", s->labeled_stmt ? stmt_to_json(s->labeled_stmt) : NULL);
            break;
        case AST_ST_THROW:
            add_expr(o, "expr", s->expr);
            break;
        case AST_ST_SYNC:
            add_expr(o, "expr", s->expr);
            add_item(o, "body", block_to_json(&s->then_block));
            break;
        case AST_ST_YIELD:
            add_expr(o, "expr", s->expr);
            break;
        case AST_ST_FOREACH:
            add_expr(o, "expr", s->expr);
            if (s->name) cJSON_AddStringToObject(o, "name", s->name);
            add_item(o, "body", block_to_json(&s->then_block));
            break;
        case AST_ST_LOCAL_CLASS:
            cJSON_AddStringToObject(o, "name", safe(s->local_class_name));
            cJSON_AddNumberToObject(o, "class_kind", s->local_class_kind);
            break;
        case AST_ST_TRY: {
            add_item(o, "body", block_to_json(&s->try_block));
            cJSON *res = cJSON_CreateArray();
            for (int i = 0; i < s->resource_count; i++) {
                cJSON *ro = cJSON_CreateObject();
                cJSON_AddStringToObject(ro, "name", safe(s->resources[i].var_name));
                add_expr(ro, "init", s->resources[i].init);
                push_item(res, ro);
            }
            cJSON_AddItemToObject(o, "resources", res);
            cJSON *cs = cJSON_CreateArray();
            for (int i = 0; i < s->catch_count; i++) {
                cJSON *co = cJSON_CreateObject();
                cJSON *ts = cJSON_CreateArray();
                for (int j = 0; j < s->catches[i].type_count; j++)
                    push_item(ts, cJSON_CreateString(safe(s->catches[i].type_names[j])));
                cJSON_AddItemToObject(co, "types", ts);
                cJSON_AddStringToObject(co, "name", safe(s->catches[i].var_name));
                cJSON_AddItemToObject(co, "body", block_to_json(&s->catches[i].body));
                push_item(cs, co);
            }
            cJSON_AddItemToObject(o, "catches", cs);
            if (s->has_finally)
                cJSON_AddItemToObject(o, "finally", block_to_json(&s->finally_block));
            break;
        }
        case AST_ST_SWITCH: {
            add_expr(o, "selector", s->expr);
            cJSON *cases = cJSON_CreateArray();
            for (int i = 0; i < s->case_count; i++) {
                cJSON *c = cJSON_CreateObject();
                if (s->cases[i].is_default) {
                    cJSON_AddBoolToObject(c, "default", 1);
                } else {
                    add_expr(c, "label", s->cases[i].label);
                    cJSON *labs = cJSON_CreateArray();
                    for (int j = 0; j < s->cases[i].label_count; j++) {
                        AstExpr *le = s->cases[i].labels ? s->cases[i].labels[j] : NULL;
                        push_item(labs, le ? expr_to_json(le) : NULL);
                    }
                    cJSON_AddItemToObject(c, "labels", labs);
                    cJSON_AddNumberToObject(c, "value", s->cases[i].value);
                }
                cJSON_AddBoolToObject(c, "arrow", s->cases[i].arrow ? 1 : 0);
                cJSON_AddItemToObject(c, "body", block_to_json(&s->cases[i].body));
                push_item(cases, c);
            }
            cJSON_AddItemToObject(o, "cases", cases);
            break;
        }
        case AST_ST_CTOR_CALL: {
            cJSON_AddStringToObject(o, "target", s->is_super ? "super" : "this");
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

static cJSON *method_to_json(const AstMethod *m) {
    cJSON *o = cJSON_CreateObject();
    if (!o) return NULL;
    cJSON_AddStringToObject(o, "name", safe(m->name));
    cJSON_AddNumberToObject(o, "line", m->line);
    cJSON_AddNumberToObject(o, "col", m->col);
    cJSON_AddStringToObject(o, "return_type", type_name(m->return_type));
    cJSON_AddBoolToObject(o, "is_static", m->is_static ? 1 : 0);
    cJSON_AddBoolToObject(o, "is_ctor", m->is_ctor ? 1 : 0);
    if (m->is_abstract) cJSON_AddBoolToObject(o, "is_abstract", 1);
    if (m->is_default) cJSON_AddBoolToObject(o, "is_default", 1);
    if (m->is_compact_ctor) cJSON_AddBoolToObject(o, "is_compact_ctor", 1);
    if (m->type_params) cJSON_AddStringToObject(o, "type_params", m->type_params);
    if (m->annotations) cJSON_AddStringToObject(o, "annotations", m->annotations);
    cJSON_AddStringToObject(o, "access", access_name(m->access));

    cJSON *params = cJSON_CreateArray();
    for (int i = 0; i < m->param_count && m->params; i++) {
        cJSON *p = cJSON_CreateObject();
        cJSON_AddStringToObject(p, "name", safe(m->params[i].name));
        cJSON_AddStringToObject(p, "type", type_name(m->params[i].type));
        if (m->params[i].annotations)
            cJSON_AddStringToObject(p, "annotations", m->params[i].annotations);
        push_item(params, p);
    }
    cJSON_AddItemToObject(o, "params", params);
    if (m->throws_count > 0) {
        cJSON *ts = cJSON_CreateArray();
        for (int i = 0; i < m->throws_count; i++)
            push_item(ts, cJSON_CreateString(safe(m->throws_names[i])));
        cJSON_AddItemToObject(o, "throws", ts);
    }

    add_item(o, "body", block_to_json(&m->body));
    return o;
}

static cJSON *class_to_json(const AstClass *cl) {
    cJSON *o = cJSON_CreateObject();
    if (!o) return NULL;
    cJSON_AddStringToObject(o, "name", safe(cl->name));
    cJSON_AddStringToObject(o, "super", safe(cl->super_name));
    if (cl->is_interface) cJSON_AddBoolToObject(o, "is_interface", 1);
    if (cl->is_abstract) cJSON_AddBoolToObject(o, "is_abstract", 1);
    if (cl->is_enum) cJSON_AddBoolToObject(o, "is_enum", 1);
    if (cl->is_record) cJSON_AddBoolToObject(o, "is_record", 1);
    if (cl->is_annotation) cJSON_AddBoolToObject(o, "is_annotation", 1);
    if (cl->is_sealed) cJSON_AddBoolToObject(o, "is_sealed", 1);
    if (cl->is_nested) cJSON_AddBoolToObject(o, "is_nested", 1);
    if (cl->is_local) cJSON_AddBoolToObject(o, "is_local", 1);
    if (cl->is_anonymous) cJSON_AddBoolToObject(o, "is_anonymous", 1);
    if (cl->type_params) cJSON_AddStringToObject(o, "type_params", cl->type_params);
    if (cl->annotations) cJSON_AddStringToObject(o, "annotations", cl->annotations);
    if (cl->permit_count > 0) {
        cJSON *ps = cJSON_CreateArray();
        for (int i = 0; i < cl->permit_count; i++)
            push_item(ps, cJSON_CreateString(safe(cl->permit_names[i])));
        cJSON_AddItemToObject(o, "permits", ps);
    }
    if (cl->record_param_count > 0) {
        cJSON *rp = cJSON_CreateArray();
        for (int i = 0; i < cl->record_param_count; i++) {
            cJSON *po = cJSON_CreateObject();
            cJSON_AddStringToObject(po, "name", safe(cl->record_params[i].name));
            cJSON_AddStringToObject(po, "type", type_name(cl->record_params[i].type));
            if (cl->record_params[i].annotations)
                cJSON_AddStringToObject(po, "annotations", cl->record_params[i].annotations);
            push_item(rp, po);
        }
        cJSON_AddItemToObject(o, "record_params", rp);
    }
    cJSON *ifaces = cJSON_CreateArray();
    for (int i = 0; i < cl->iface_count && cl->ifaces; i++) {
        push_item(ifaces, cJSON_CreateString(cl->ifaces[i]));
    }
    cJSON_AddItemToObject(o, "interfaces", ifaces);
    cJSON_AddBoolToObject(o, "is_public", cl->is_public ? 1 : 0);
    cJSON_AddNumberToObject(o, "line", cl->line);
    cJSON_AddNumberToObject(o, "col", cl->col);

    cJSON *fields = cJSON_CreateArray();
    for (int i = 0; i < cl->field_count && cl->fields; i++) {
        const AstField *f = &cl->fields[i];
        cJSON *fo = cJSON_CreateObject();
        cJSON_AddStringToObject(fo, "name", safe(f->name));
        cJSON_AddStringToObject(fo, "type", type_name(f->type));
        cJSON_AddBoolToObject(fo, "is_static", f->is_static ? 1 : 0);
        cJSON_AddStringToObject(fo, "access", access_name(f->access));
        if (f->init) add_expr(fo, "init", f->init);
        if (f->annotations)
            cJSON_AddStringToObject(fo, "annotations", f->annotations);
        push_item(fields, fo);
    }
    cJSON_AddItemToObject(o, "fields", fields);

    cJSON *methods = cJSON_CreateArray();
    for (int i = 0; i < cl->method_count && cl->methods; i++) {
        push_item(methods, method_to_json(&cl->methods[i]));
    }
    cJSON_AddItemToObject(o, "methods", methods);
    if (cl->nested_count > 0) {
        cJSON *nested = cJSON_CreateArray();
        for (int i = 0; i < cl->nested_count && cl->nested; i++) {
            push_item(nested, class_to_json(&cl->nested[i]));
        }
        cJSON_AddItemToObject(o, "nested", nested);
    }
    return o;
}

char *ast_to_json(const AstProgram *program) {
    if (!program) return NULL;
    cJSON *root = cJSON_CreateObject();
    if (!root) return NULL;
    cJSON_AddStringToObject(root, "src_name", safe(program->src_name));
    if (program->pkg) cJSON_AddStringToObject(root, "pkg", program->pkg);
    cJSON *imports = cJSON_CreateArray();
    for (int i = 0; i < program->import_count && program->imports; i++) {
        cJSON *io = cJSON_CreateObject();
        cJSON_AddStringToObject(io, "name", safe(program->imports[i].name));
        cJSON_AddBoolToObject(io, "is_wildcard", program->imports[i].is_wildcard ? 1 : 0);
        if (program->imports[i].is_static)
            cJSON_AddBoolToObject(io, "is_static", 1);
        cJSON_AddNumberToObject(io, "line", program->imports[i].line);
        cJSON_AddNumberToObject(io, "col", program->imports[i].col);
        push_item(imports, io);
    }
    cJSON_AddItemToObject(root, "imports", imports);
    cJSON_AddNumberToObject(root, "class_count", program->class_count);
    cJSON *classes = cJSON_CreateArray();
    for (int i = 0; i < program->class_count && program->classes; i++) {
        push_item(classes, class_to_json(&program->classes[i]));
    }
    cJSON_AddItemToObject(root, "classes", classes);
    char *text = cJSON_Print(root);
    cJSON_Delete(root);
    return text;
}

void ast_json_free(char *text) {
    if (text) cJSON_free(text);
}
