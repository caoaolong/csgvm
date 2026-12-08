#!/usr/bin/env bash
# 校验 class major=52 且分支方法含 StackMapTable
set -u

ROOT=$(cd "$(dirname "$0")/.." && pwd)
CSGC="$ROOT/build/csgc"
CSGP="$ROOT/build/csgp"
CASEDIR="$ROOT/tests/cases"
WORK="$ROOT/build/tests/stackmap"
mkdir -p "$WORK"

PY=$(command -v python3 || command -v python || true)

pass=0
fail=0
ok()  { printf '  ok   %s\n' "$1"; pass=$((pass + 1)); }
bad() { printf '  FAIL %s: %s\n' "$1" "$2"; fail=$((fail + 1)); }

printf 'csgc StackMapTable 测试\n\n'

rm -f "$WORK"/*

if ! "$CSGC" "$CASEDIR/if_else_return.java" -o "$WORK/IfElse.class" >/dev/null 2>"$WORK/csgc.err"; then
    bad "编译 if_else_return" "失败"
    sed -n '1,5p' "$WORK/csgc.err" | sed 's/^/         /'
else
    ok "编译 if_else_return"
fi

if ! "$CSGC" "$CASEDIR/main.java" -o "$WORK/Main.class" >/dev/null 2>&1; then
    bad "编译 main" "失败"
else
    ok "编译 main"
fi

if ! "$CSGC" "$CASEDIR/logic.java" -o "$WORK/Logic.class" >/dev/null 2>&1; then
    bad "编译 logic" "失败"
else
    ok "编译 logic"
fi

# csgp 打印 major
if [ -x "$CSGP" ] && [ -f "$WORK/IfElse.class" ]; then
    if "$CSGP" "$WORK/IfElse.class" >"$WORK/ifelse.txt" 2>/dev/null &&
       grep -q 'major version: 52' "$WORK/ifelse.txt"; then
        ok "csgp 显示 major 52"
    else
        bad "major" "csgp 未显示 major version: 52"
        sed -n '1,8p' "$WORK/ifelse.txt" | sed 's/^/         /'
    fi
fi

if [ -n "$PY" ] && [ -f "$WORK/IfElse.class" ] && [ -f "$WORK/Main.class" ] && [ -f "$WORK/Logic.class" ]; then
    if "$PY" - "$WORK/IfElse.class" "$WORK/Main.class" "$WORK/Logic.class" <<'PYEOF'
import struct, sys

def u2(b, off):
    return struct.unpack_from('>H', b, off)[0]

def u4(b, off):
    return struct.unpack_from('>I', b, off)[0]

def parse_cp(data):
    assert u4(data, 0) == 0xCAFEBABE
    major = u2(data, 6)
    cp_count = u2(data, 8)
    cp = [None] * cp_count
    i = 1
    off = 10
    while i < cp_count:
        tag = data[off]
        off += 1
        if tag == 1:
            length = u2(data, off); off += 2
            cp[i] = ('utf8', data[off:off+length].decode('utf-8'))
            off += length
        elif tag in (7, 8, 16, 19, 20):
            cp[i] = (tag, u2(data, off)); off += 2
        elif tag in (3, 4, 9, 10, 11, 12, 17, 18):
            cp[i] = (tag, u2(data, off), u2(data, off+2)); off += 4
        elif tag in (5, 6):
            cp[i] = (tag,); off += 8; i += 1
        else:
            raise AssertionError('unknown cp tag %d' % tag)
        i += 1
    return major, cp, off

def utf8(cp, idx):
    e = cp[idx]
    assert e and e[0] == 'utf8'
    return e[1]

def has_stackmap(data):
    major, cp, off = parse_cp(data)
    assert major == 52, major
    # access, this, super
    off += 6
    interfaces = u2(data, off); off += 2 + interfaces * 2
    fields = u2(data, off); off += 2
    for _ in range(fields):
        off += 6
        attrs = u2(data, off); off += 2
        for _ in range(attrs):
            off += 6 + u4(data, off + 2)
    methods = u2(data, off); off += 2
    found = False
    for _ in range(methods):
        off += 6
        attrs = u2(data, off); off += 2
        for _ in range(attrs):
            name_i = u2(data, off)
            alen = u4(data, off + 2)
            name = utf8(cp, name_i)
            body = data[off + 6: off + 6 + alen]
            off += 6 + alen
            if name != 'Code':
                continue
            # Code: max_stack u2, max_locals u2, code_len u4, code, exc u2, subattrs
            code_len = u4(body, 4)
            p = 8 + code_len
            p += 2  # exceptions
            sub = u2(body, p); p += 2
            for _ in range(sub):
                sn = utf8(cp, u2(body, p))
                sl = u4(body, p + 2)
                if sn == 'StackMapTable':
                    entries = u2(body, p + 6)
                    assert entries >= 1, 'StackMapTable empty'
                    found = True
                p += 6 + sl
    return found

assert has_stackmap(open(sys.argv[1], 'rb').read()), 'if_else_return 缺少 StackMapTable'
assert has_stackmap(open(sys.argv[3], 'rb').read()), 'logic 缺少 StackMapTable'

# main 无分支：允许没有 StackMapTable，但 major 必须 52
main = open(sys.argv[2], 'rb').read()
major, _, _ = parse_cp(main)
assert major == 52, major

print('      major=52，分支方法含 StackMapTable')
PYEOF
    then
        ok "class 结构校验"
    else
        bad "class 结构" "校验失败"
    fi
else
    printf '  skip 结构深度校验（未找到 python 或 class 缺失）\n'
fi

printf '\n通过 %d 个，失败 %d 个\n' "$pass" "$fail"
[ "$fail" -eq 0 ]
