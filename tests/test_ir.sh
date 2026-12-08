#!/usr/bin/env bash
# 校验 csgc --ir 导出的 IR Tree JSON
set -u

ROOT=$(cd "$(dirname "$0")/.." && pwd)
CSGC="$ROOT/build/csgc"
CSGV="$ROOT/build/csgv"
CASEDIR="$ROOT/tests/cases"
WORK="$ROOT/build/tests/ir"
mkdir -p "$WORK"

PY=$(command -v python3 || command -v python || true)

pass=0
fail=0
ok()  { printf '  ok   %s\n' "$1"; pass=$((pass + 1)); }
bad() { printf '  FAIL %s: %s\n' "$1" "$2"; fail=$((fail + 1)); }

printf 'csgc --ir 测试\n\n'

rm -f "$WORK"/*

# 1) 带 --ir 编译（--ir 放在最前，验证参数顺序无关）
if "$CSGC" --ir "$CASEDIR/arrays.java" -o "$WORK/Arrays.class" \
        >"$WORK/csgc.out" 2>"$WORK/csgc.err"; then
    ok "带 --ir 编译成功"
else
    bad "编译" "csgc 返回失败"
    sed -n '1,3p' "$WORK/csgc.err" | sed 's/^/         /'
fi

[ -f "$WORK/Arrays.class" ] && ok "class 文件生成" || bad "class 文件" "未生成"
[ -f "$WORK/Arrays.ir.json" ]  && ok "IR JSON 文件生成"  || bad "IR JSON 文件" "未生成"

# 2) class 仍可正常运行，输出与期望一致
if [ -f "$WORK/Arrays.class" ]; then
    if "$CSGV" "$WORK/Arrays.class" >"$WORK/run.txt" 2>"$WORK/run.err" &&
       diff -u "$CASEDIR/arrays.out" "$WORK/run.txt" >/dev/null 2>&1; then
        ok "class 运行结果不变"
    else
        bad "class 运行" "输出与 arrays.out 不一致"
    fi
fi

# 3) 不带 --ir 不应生成 .ir.json（回归）
if "$CSGC" "$CASEDIR/main.java" -o "$WORK/Plain.class" >/dev/null 2>&1; then
    if [ -f "$WORK/Plain.class" ] && [ ! -f "$WORK/Plain.ir.json" ]; then
        ok "不带 --ir 时不生成 IR JSON"
    else
        bad "回归" "不带 --ir 时行为被改变"
    fi
else
    bad "回归" "不带 --ir 编译失败"
fi

# 4) 输出路径没有扩展名时应追加 .ir.json
if "$CSGC" --ir "$CASEDIR/main.java" -o "$WORK/NoExt" >/dev/null 2>&1; then
    [ -f "$WORK/NoExt.ir.json" ] && ok "无扩展名路径推导" || bad "路径推导" "NoExt.ir.json 未生成"
else
    bad "路径推导" "编译失败"
fi

# 5) if/else 用例，用于校验嵌套 then/else
if "$CSGC" --ir "$CASEDIR/if_else_return.java" -o "$WORK/IfElse.class" >/dev/null 2>&1; then
    ok "if/else 用例编译"
else
    bad "if/else 用例" "编译失败"
fi

# 6) 编译期报错（字节码未生成）时不应导出 JSON
if "$CSGC" --ir "$CASEDIR/array_bad_type.java" -o "$WORK/Bad.class" >/dev/null 2>&1; then
    bad "编译失败用例" "竟然编译成功"
elif [ ! -f "$WORK/Bad.ir.json" ]; then
    ok "编译失败时不导出 IR JSON"
else
    bad "编译失败用例" "不应生成 IR JSON"
fi

# 7) JSON 深度校验
if [ -n "$PY" ] && [ -f "$WORK/Arrays.ir.json" ]; then
    if "$PY" - "$WORK/Arrays.ir.json" "$WORK/IfElse.ir.json" <<'PYEOF'
import json, sys

with open(sys.argv[1], encoding='utf-8') as f:
    d = json.load(f)
assert d['class_name'] == 'Arrays', d.get('class_name')
assert str(d['src_name']).endswith('arrays.java'), d.get('src_name')
assert isinstance(d['methods'], list) and len(d['methods']) == 2
for m in d['methods']:
    assert 'name' in m and 'return_type' in m and 'line' in m
    assert isinstance(m['params'], list)
    assert isinstance(m['locals'], dict) and isinstance(m['locals']['vars'], list)
    assert isinstance(m['stmts'], list) and m['stmts']

kinds = set()
def walk(n):
    if isinstance(n, dict):
        if 'kind' in n: kinds.add(n['kind'])
        for v in n.values(): walk(v)
    elif isinstance(n, list):
        for v in n: walk(v)
walk(d)
need = {
    'ST_DECL', 'ST_ASSIGN', 'ST_ARRAY_STORE', 'ST_WHILE', 'ST_PRINT',
    'ST_RETURN', 'EX_INT', 'EX_LOCAL', 'EX_BIN', 'EX_CMP', 'EX_CALL',
    'EX_NEW_ARRAY', 'EX_ARRAY_LOAD', 'EX_ARRAY_LENGTH',
}
assert not (need - kinds), '缺少节点类型: %s' % sorted(need - kinds)

while_ok = False
def find_while(n):
    global while_ok
    if isinstance(n, dict):
        if n.get('kind') == 'ST_WHILE' and isinstance(n.get('body'), list) and n['body']:
            while_ok = True
        for v in n.values(): find_while(v)
    elif isinstance(n, list):
        for v in n: find_while(v)
find_while(d)
assert while_ok, '未找到 ST_WHILE 的嵌套语句体'

with open(sys.argv[2], encoding='utf-8') as f:
    e = json.load(f)
if_ok = False
def find_if(n):
    global if_ok
    if isinstance(n, dict):
        if (n.get('kind') == 'ST_IF' and isinstance(n.get('then'), list) and n['then']
                and isinstance(n.get('else'), list) and n['else']):
            if_ok = True
        for v in n.values(): find_if(v)
    elif isinstance(n, list):
        for v in n: find_if(v)
find_if(e)
assert if_ok, '未找到带 else 分支的 ST_IF'

print('      结构校验通过：%d 种节点' % len(kinds))
PYEOF
    then
        ok "JSON 结构校验通过"
    else
        bad "JSON 结构" "校验失败"
    fi
else
    printf '  skip JSON 深度校验（未找到 python 或 JSON 缺失）\n'
fi

printf '\n通过 %d 个，失败 %d 个\n' "$pass" "$fail"
[ "$fail" -eq 0 ]
