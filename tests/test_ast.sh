#!/usr/bin/env bash
# 校验 csgc --ast 导出的 AST Tree JSON
set -u

ROOT=$(cd "$(dirname "$0")/.." && pwd)
CSGC="$ROOT/build/csgc"
CSGV="$ROOT/build/csgv"
CASEDIR="$ROOT/tests/cases"
WORK="$ROOT/build/tests/ast"
mkdir -p "$WORK"

PY=$(command -v python3 || command -v python || true)

pass=0
fail=0
ok()  { printf '  ok   %s\n' "$1"; pass=$((pass + 1)); }
bad() { printf '  FAIL %s: %s\n' "$1" "$2"; fail=$((fail + 1)); }

printf 'csgc --ast 测试\n\n'

rm -f "$WORK"/*

# 1) 带 --ast 编译（--ast 放在最前，验证参数顺序无关）
if "$CSGC" --ast "$CASEDIR/arrays.java" -o "$WORK/Arrays.class" \
        >"$WORK/csgc.out" 2>"$WORK/csgc.err"; then
    ok "带 --ast 编译成功"
else
    bad "编译" "csgc 返回失败"
    sed -n '1,3p' "$WORK/csgc.err" | sed 's/^/         /'
fi

[ -f "$WORK/Arrays.class" ] && ok "class 文件生成" || bad "class 文件" "未生成"
[ -f "$WORK/Arrays.ast.json" ] && ok "AST JSON 文件生成" || bad "AST JSON 文件" "未生成"

# 2) class 仍可正常运行
if [ -f "$WORK/Arrays.class" ]; then
    if "$CSGV" "$WORK/Arrays.class" >"$WORK/run.txt" 2>"$WORK/run.err" &&
       diff -u "$CASEDIR/arrays.out" "$WORK/run.txt" >/dev/null 2>&1; then
        ok "class 运行结果不变"
    else
        bad "class 运行" "输出与 arrays.out 不一致"
    fi
fi

# 3) 不带 --ast 不应生成 .ast.json
if "$CSGC" "$CASEDIR/main.java" -o "$WORK/Plain.class" >/dev/null 2>&1; then
    if [ -f "$WORK/Plain.class" ] && [ ! -f "$WORK/Plain.ast.json" ]; then
        ok "不带 --ast 时不生成 AST JSON"
    else
        bad "回归" "不带 --ast 时行为被改变"
    fi
else
    bad "回归" "不带 --ast 编译失败"
fi

# 4) 输出路径没有扩展名时应追加 .ast.json
if "$CSGC" --ast "$CASEDIR/main.java" -o "$WORK/NoExt" >/dev/null 2>&1; then
    [ -f "$WORK/NoExt.ast.json" ] && ok "无扩展名路径推导" || bad "路径推导" "NoExt.ast.json 未生成"
else
    bad "路径推导" "编译失败"
fi

# 5) --ast 与 --ir 可同时导出且文件不冲突
if "$CSGC" --ast --ir "$CASEDIR/logic.java" -o "$WORK/Logic.class" >/dev/null 2>&1; then
    if [ -f "$WORK/Logic.ast.json" ] && [ -f "$WORK/Logic.ir.json" ]; then
        ok "--ast 与 --ir 同时导出"
    else
        bad "双导出" "缺少 .ast.json 或 .ir.json"
    fi
else
    bad "双导出" "编译失败"
fi

# 6) 编译期报错时不应导出 AST JSON
if "$CSGC" --ast "$CASEDIR/array_bad_type.java" -o "$WORK/Bad.class" >/dev/null 2>&1; then
    bad "编译失败用例" "竟然编译成功"
elif [ ! -f "$WORK/Bad.ast.json" ]; then
    ok "编译失败时不导出 AST JSON"
else
    bad "编译失败用例" "不应生成 AST JSON"
fi

# 7) JSON 深度校验：名字引用 + for 节点
if [ -n "$PY" ] && [ -f "$WORK/Arrays.ast.json" ] && [ -f "$WORK/Logic.ast.json" ]; then
    if "$PY" - "$WORK/Arrays.ast.json" "$WORK/Logic.ast.json" <<'PYEOF'
import json, sys

with open(sys.argv[1], encoding='utf-8') as f:
    d = json.load(f)
assert d['class_name'] == 'Arrays', d.get('class_name')
assert str(d['src_name']).endswith('arrays.java'), d.get('src_name')
assert isinstance(d['methods'], list) and len(d['methods']) == 2
for m in d['methods']:
    assert 'name' in m and 'return_type' in m and 'line' in m
    assert isinstance(m['params'], list)
    assert isinstance(m['body'], list) and m['body']
    assert 'locals' not in m

kinds = set()
def walk(n):
    if isinstance(n, dict):
        if 'kind' in n: kinds.add(n['kind'])
        for v in n.values(): walk(v)
    elif isinstance(n, list):
        for v in n: walk(v)
walk(d)
need = {
    'AST_ST_DECL', 'AST_ST_ASSIGN', 'AST_ST_ARRAY_STORE', 'AST_ST_WHILE',
    'AST_ST_PRINT', 'AST_ST_RETURN',
    'AST_EX_INT', 'AST_EX_NAME', 'AST_EX_BIN', 'AST_EX_CMP', 'AST_EX_CALL',
    'AST_EX_NEW_ARRAY', 'AST_EX_ARRAY_LOAD', 'AST_EX_ARRAY_LENGTH',
}
assert not (need - kinds), '缺少节点类型: %s' % sorted(need - kinds)
assert 'EX_LOCAL' not in kinds and 'AST_EX_LOCAL' not in kinds

name_ok = False
def find_name(n):
    global name_ok
    if isinstance(n, dict):
        if n.get('kind') == 'AST_EX_NAME' and isinstance(n.get('name'), str) and n['name']:
            name_ok = True
        for v in n.values(): find_name(v)
    elif isinstance(n, list):
        for v in n: find_name(v)
find_name(d)
assert name_ok, '未找到 AST_EX_NAME'

with open(sys.argv[2], encoding='utf-8') as f:
    e = json.load(f)
for_ok = False
def find_for(n):
    global for_ok
    if isinstance(n, dict):
        if (n.get('kind') == 'AST_ST_FOR' and isinstance(n.get('body'), list)
                and ('init' in n) and ('cond' in n) and ('update' in n)):
            for_ok = True
        for v in n.values(): find_for(v)
    elif isinstance(n, list):
        for v in n: find_for(v)
find_for(e)
assert for_ok, '未找到 AST_ST_FOR'

print('      结构校验通过：%d 种节点' % len(kinds))
PYEOF
    then
        ok "AST JSON 结构校验通过"
    else
        bad "AST JSON 结构" "校验失败"
    fi
else
    printf '  skip AST JSON 深度校验（未找到 python 或 JSON 缺失）\n'
fi

printf '\n通过 %d 个，失败 %d 个\n' "$pass" "$fail"
[ "$fail" -eq 0 ]
