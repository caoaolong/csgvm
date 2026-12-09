#!/usr/bin/env bash
# 校验 csgc --class 导出的 ClassFile JSON
set -u

ROOT=$(cd "$(dirname "$0")/.." && pwd)
CSGC="$ROOT/build/csgc"
CSGV="$ROOT/build/csgv"
CASEDIR="$ROOT/tests/cases"
WORK="$ROOT/build/tests/classjson"
mkdir -p "$WORK"

PY=$(command -v python3 || command -v python || true)

pass=0
fail=0
ok()  { printf '  ok   %s\n' "$1"; pass=$((pass + 1)); }
bad() { printf '  FAIL %s: %s\n' "$1" "$2"; fail=$((fail + 1)); }

printf 'csgc --class 测试\n\n'

rm -f "$WORK"/*

# 1) 带 --class 编译
if "$CSGC" --class "$CASEDIR/main.java" -o "$WORK/Main.class" \
        >"$WORK/csgc.out" 2>"$WORK/csgc.err"; then
    ok "带 --class 编译成功"
else
    bad "编译" "csgc 返回失败"
    sed -n '1,3p' "$WORK/csgc.err" | sed 's/^/         /'
fi

[ -f "$WORK/Main.class" ] && ok "class 文件生成" || bad "class 文件" "未生成"
[ -f "$WORK/Main.class.json" ] && ok "Class JSON 文件生成" || bad "Class JSON 文件" "未生成"

# 2) class 仍可正常运行
if [ -f "$WORK/Main.class" ]; then
    if "$CSGV" "$WORK/Main.class" >"$WORK/run.txt" 2>"$WORK/run.err" &&
       diff -u "$CASEDIR/main.out" "$WORK/run.txt" >/dev/null 2>&1; then
        ok "class 运行结果不变"
    else
        bad "class 运行" "输出与 main.out 不一致"
    fi
fi

# 3) 不带 --class 不应生成 .class.json
if "$CSGC" "$CASEDIR/main.java" -o "$WORK/Plain.class" >/dev/null 2>&1; then
    if [ -f "$WORK/Plain.class" ] && [ ! -f "$WORK/Plain.class.json" ]; then
        ok "不带 --class 时不生成 Class JSON"
    else
        bad "回归" "不带 --class 时行为被改变"
    fi
else
    bad "回归" "不带 --class 编译失败"
fi

# 4) JSON 结构粗检
# 路径必须走 argv 传入：Git Bash 只对子进程参数做 POSIX→Windows 转换，
# 内联进 -c 脚本文本里的 /d/... 会被 Windows 原生 Python 当成不存在的路径。
if [ -n "$PY" ] && [ -f "$WORK/Main.class.json" ]; then
    if "$PY" - "$WORK/Main.class.json" >"$WORK/json_check.log" 2>&1 <<'PYEOF'
import json, sys
with open(sys.argv[1], encoding='utf-8') as f:
    d = json.load(f)
assert 'constant_pool' in d and isinstance(d['constant_pool'], list)
assert 'methods' in d and isinstance(d['methods'], list)
assert d.get('this_class') == 'Main'
assert any(m.get('name') == 'main' for m in d['methods'])
m = next(m for m in d['methods'] if m.get('name') == 'main')
assert 'code' in m and isinstance(m['code'], list)
assert any(ins.get('mnemonic') == 'getstatic' for ins in m['code'])
print('      结构校验通过：cp=%d，methods=%d' % (len(d['constant_pool']), len(d['methods'])))
PYEOF
    then
        ok "JSON 结构校验通过"
        sed -n '$p' "$WORK/json_check.log" | sed 's/^/     /'
    else
        bad "JSON 结构" "字段不符合预期"
        sed -n '$p' "$WORK/json_check.log" | sed 's/^/         /'
    fi
else
    bad "JSON 结构" "缺少 python 或 JSON 文件"
fi

# 5) 编译失败时不应导出
if "$CSGC" --class "$CASEDIR/array_bad_type.java" -o "$WORK/Bad.class" >/dev/null 2>&1; then
    bad "编译失败用例" "竟然编译成功"
elif [ ! -f "$WORK/Bad.class.json" ]; then
    ok "编译失败时不导出 Class JSON"
else
    bad "编译失败用例" "不应生成 Class JSON"
fi

printf '\n通过 %d 个，失败 %d 个\n' "$pass" "$fail"
[ "$fail" -eq 0 ]
