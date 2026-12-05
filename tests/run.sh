#!/usr/bin/env bash
# csgvm 回归测试驱动
#
# 每个用例由 tests/cases 下四个同名文件组成：
#   name.java     必填，源码
#   name.out      期望 stdout（逐字节比较）
#   name.err      期望「编译失败」，文件内每一行都必须出现在 stderr 中
#   name.runerr   期望「编译成功但运行失败」，匹配规则同上
#
# name.err 优先于 name.runerr，name.out 只在两者都不存在时比较。
set -uo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
CSGC="$ROOT/build/csgc"
CSGV="$ROOT/build/csgv"
CSGP="$ROOT/build/csgp"
CASEDIR="$ROOT/tests/cases"
WORK="$ROOT/build/tests"

for tool in "$CSGC" "$CSGV" "$CSGP"; do
    if [ ! -x "$tool" ]; then
        printf '缺少可执行文件：%s\n请先运行 make\n' "$tool"
        exit 1
    fi
done
mkdir -p "$WORK"

pass=0
fail=0

report_fail() {
    printf '  FAIL %-18s %s\n' "$1" "$2"
    fail=$((fail + 1))
}

# 校验 stderr 中是否包含期望文件里的每一行片段
contains_all() {
    local actual=$1
    local expect=$2
    local line
    while IFS= read -r line || [ -n "$line" ]; do
        [ -z "$line" ] && continue
        if ! grep -qF -- "$line" "$actual"; then
            printf '        缺少片段：%s\n' "$line"
            return 1
        fi
    done < "$expect"
    return 0
}

printf 'csgvm 回归测试\n\n'

for src in "$CASEDIR"/*.java; do
    [ -e "$src" ] || continue
    name=$(basename "$src" .java)
    dir="$WORK/$name"
    cls="$dir/$name.class"
    errf="$dir/stderr.txt"
    mkdir -p "$dir"

    if [ -f "$CASEDIR/$name.err" ]; then
        if "$CSGC" "$src" -o "$cls" >"$dir/stdout.txt" 2>"$errf"; then
            report_fail "$name" "应当编译失败，但成功了"
            continue
        fi
        if contains_all "$errf" "$CASEDIR/$name.err"; then
            printf '  ok   %-18s 编译期报错，符合预期\n' "$name"
            pass=$((pass + 1))
        else
            report_fail "$name" "错误信息不符合预期"
            sed -n '1,5p' "$errf" | sed 's/^/         /'
        fi
        continue
    fi

    if ! "$CSGC" "$src" -o "$cls" >"$dir/stdout.txt" 2>"$errf"; then
        report_fail "$name" "编译失败"
        sed -n '1,5p' "$errf" | sed 's/^/         /'
        continue
    fi

    if ! "$CSGP" "$cls" -c >"$dir/dump.txt" 2>&1; then
        report_fail "$name" "csgp 反汇编失败"
        sed -n '1,5p' "$dir/dump.txt" | sed 's/^/         /'
        continue
    fi

    if [ -f "$CASEDIR/$name.runerr" ]; then
        if "$CSGV" "$cls" >"$dir/run.txt" 2>"$errf"; then
            report_fail "$name" "应当运行失败，但成功了"
            continue
        fi
        if contains_all "$errf" "$CASEDIR/$name.runerr"; then
            printf '  ok   %-18s 运行时异常，符合预期\n' "$name"
            pass=$((pass + 1))
        else
            report_fail "$name" "运行时错误信息不符合预期"
        fi
        continue
    fi

    if ! "$CSGV" "$cls" >"$dir/run.txt" 2>"$errf"; then
        report_fail "$name" "运行失败"
        sed -n '1,5p' "$errf" | sed 's/^/         /'
        continue
    fi

    if [ -f "$CASEDIR/$name.out" ]; then
        if diff -u "$CASEDIR/$name.out" "$dir/run.txt" >"$dir/diff.txt"; then
            printf '  ok   %-18s %s 行输出匹配\n' "$name" "$(wc -l < "$dir/run.txt" | tr -d ' ')"
            pass=$((pass + 1))
        else
            report_fail "$name" "输出与期望不一致"
            sed -n '1,12p' "$dir/diff.txt" | sed 's/^/         /'
        fi
    else
        printf '  ok   %-18s 编译与运行通过（无期望输出）\n' "$name"
        pass=$((pass + 1))
    fi
done

printf '\n通过 %d 个，失败 %d 个\n' "$pass" "$fail"
[ "$fail" -eq 0 ]
