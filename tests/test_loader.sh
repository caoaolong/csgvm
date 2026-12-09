#!/usr/bin/env bash
# 应用类加载器：双文件编译 + -cp 运行
set -uo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
CSGC="$ROOT/build/csgc"
CSGV="$ROOT/build/csgv"
CASEDIR="$ROOT/tests/cases/loader"
WORK="$ROOT/build/tests/loader"

for tool in "$CSGC" "$CSGV"; do
    if [ ! -x "$tool" ]; then
        printf '缺少可执行文件：%s\n请先运行 make\n' "$tool"
        exit 1
    fi
done

rm -rf "$WORK"
mkdir -p "$WORK"

pass=0
fail=0
ok()  { printf '  ok   %s\n' "$1"; pass=$((pass + 1)); }
bad() { printf '  FAIL %s: %s\n' "$1" "$2"; fail=$((fail + 1)); }

printf '应用类加载器测试\n\n'

# 1) 先编译被依赖类 Util
if "$CSGC" "$CASEDIR/Util.java" -o "$WORK/Util.class" \
        >"$WORK/util_csgc.out" 2>"$WORK/util_csgc.err"; then
    ok "编译 Util.java"
else
    bad "编译 Util" "csgc 失败"
    sed -n '1,5p' "$WORK/util_csgc.err" | sed 's/^/         /'
fi

# 2) 用 -cp 编译 CallUtil（解析 Util.add 签名）
if "$CSGC" -cp "$WORK" "$CASEDIR/CallUtil.java" -o "$WORK/CallUtil.class" \
        >"$WORK/call_csgc.out" 2>"$WORK/call_csgc.err"; then
    ok "编译 CallUtil.java（-cp）"
else
    bad "编译 CallUtil" "csgc -cp 失败"
    sed -n '1,5p' "$WORK/call_csgc.err" | sed 's/^/         /'
fi

# 2b) classpath 分隔符回归：';' 多根；盘符路径里的 ':' 不能被当分隔符
#     （步骤 2 的 "$WORK" 在 Git Bash 下会转成 D:\...，本身就在覆盖盘符场景）
if ( cd "$ROOT" && "$CSGC" -cp "build/tests/loader;build/tests/loader" \
        "$CASEDIR/CallUtil.java" -o "$WORK/CallUtilMulti.class" \
        >"$WORK/multi_csgc.out" 2>"$WORK/multi_csgc.err" ); then
    ok "classpath 支持多根与盘符路径"
else
    bad "classpath 分隔符" "多根 -cp 解析失败"
    sed -n '1,5p' "$WORK/multi_csgc.err" | sed 's/^/         /'
fi

# 3) 用 -cp 运行
if [ -f "$WORK/CallUtil.class" ] && [ -f "$WORK/Util.class" ]; then
    if "$CSGV" -cp "$WORK" "$WORK/CallUtil.class" \
            >"$WORK/run.out" 2>"$WORK/run.err"; then
        if cmp -s "$WORK/run.out" "$CASEDIR/CallUtil.out"; then
            ok "运行 CallUtil（输出 42）"
        else
            bad "运行输出" "与期望不符"
            printf '         期望：'; cat "$CASEDIR/CallUtil.out"
            printf '         实际：'; cat "$WORK/run.out"
        fi
    else
        bad "运行 CallUtil" "csgv 失败"
        sed -n '1,5p' "$WORK/run.err" | sed 's/^/         /'
    fi
else
    bad "运行 CallUtil" "缺少 .class，跳过"
fi

printf '\n结果：%d 通过，%d 失败\n' "$pass" "$fail"
[ "$fail" -eq 0 ]
