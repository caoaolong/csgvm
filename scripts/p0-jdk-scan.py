#!/usr/bin/env python3
"""P0.5：扫描 Spring Boot 3.0.13 四个核心模块 main 源码及其直接引用的依赖类，
计算 JDK 17 类型闭包，并把用到的 JDK class 复制到 build/deps/jdk17-used。

用法：python scripts/p0-jdk-scan.py [--jdk <JDK17 home>]
"""
import argparse
import os
import re
import shutil
import sys
import zipfile
from collections import Counter, defaultdict, deque

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SB = os.path.join(ROOT, "java", "spring-boot-3.0.13")
MODULES = [
    "spring-boot",
    "spring-boot-autoconfigure",
    "spring-boot-actuator",
    "spring-boot-actuator-autoconfigure",
]
OUT_DIR = os.path.join(ROOT, "build", "deps", "jdk17-used")
JAR_DIR = os.path.join(ROOT, "build", "deps", "jars")
MANIFEST = os.path.join(ROOT, "build", "deps", "jdk17-used-manifest.txt")

CLASS_REF_RE = re.compile(r"L([A-Za-z0-9_$/]+);")
FQN_RE = re.compile(r"\bjava(?:\.[a-z_][A-Za-z0-9_]*)*\.[A-Z][A-Za-z0-9_$]*")
IMPORT_RE = re.compile(r"^\s*import\s+(static\s+)?([A-Za-z0-9_.$]+(?:\.\*)?)\s*;", re.M)
IDENT_RE = re.compile(r"\b[A-Z][A-Za-z0-9_$]*\b")


def class_refs_from_bytes(data):
    """只解析常量池，收集 CONSTANT_Class 与所有描述符/Signature 中的 L...; 类型。"""
    refs = set()
    if len(data) < 10 or data[:4] != b"\xca\xfe\xba\xbe":
        return refs
    cp_count = int.from_bytes(data[8:10], "big")
    pos = 10
    i = 1
    utf8 = []
    class_names = []
    while i < cp_count and pos < len(data):
        tag = data[pos]
        pos += 1
        if tag == 1:
            ln = int.from_bytes(data[pos:pos + 2], "big")
            pos += 2
            s = data[pos:pos + ln].decode("utf-8", "replace")
            pos += ln
            utf8.append(s)
            refs.update(CLASS_REF_RE.findall(s))
        elif tag in (3, 4):
            pos += 4
        elif tag in (5, 6):
            pos += 8
            i += 1
        elif tag in (7, 8, 16, 19, 20):
            if tag == 7:
                idx = int.from_bytes(data[pos:pos + 2], "big")
                class_names.append(idx)
            pos += 2
        elif tag in (9, 10, 11, 12, 17, 18):
            pos += 4
        elif tag == 15:
            pos += 3
        else:
            break
        i += 1
    for idx in class_names:
        if 1 <= idx <= len(utf8):
            n = utf8[idx - 1].lstrip("[")
            if n.startswith("L") and n.endswith(";"):
                n = n[1:-1]
            if n and "/" in n or (n and "." not in n):
                if n and not n.startswith("["):
                    refs.add(n)
    # 去掉数组/畸形项
    return {r for r in refs if r and not r.startswith("[")}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--jdk", default=os.environ.get("CSG_JDK17") or os.environ.get("JAVA_HOME") or "")
    args = ap.parse_args()
    if not args.jdk:
        print("error: --jdk or CSG_JDK17/JAVA_HOME required", file=sys.stderr)
        return 2
    jmods_dir = os.path.join(args.jdk, "jmods")
    if not os.path.isdir(jmods_dir):
        jmods_dir = args.jdk
    if not os.path.isdir(jmods_dir):
        print(f"error: jmods dir not found: {jmods_dir}", file=sys.stderr)
        return 2

    # 1) JDK index: binary name -> (jmod path, zip entry name, jdk module)
    print("[scan] indexing jmods...", flush=True)
    jdk_index = {}
    jdk_pkg = defaultdict(set)
    jmod_files = sorted(f for f in os.listdir(jmods_dir) if f.endswith(".jmod"))
    for jf in jmod_files:
        p = os.path.join(jmods_dir, jf)
        mod = jf[:-5]
        try:
            with zipfile.ZipFile(p) as z:
                for name in z.namelist():
                    if not (name.startswith("classes/") and name.endswith(".class")):
                        continue
                    binary = name[len("classes/"):-6]
                    if binary == "module-info":
                        continue
                    jdk_index[binary] = (p, name, mod)
                    if "/" in binary and "$" not in binary:
                        pkg = binary.rsplit("/", 1)[0].replace("/", ".")
                        jdk_pkg[pkg].add(binary.rsplit("/", 1)[1])
        except zipfile.BadZipFile:
            print(f"warning: bad jmod {jf}", file=sys.stderr)
    print(f"[scan] jdk classes indexed: {len(jdk_index)}", flush=True)

    # 2) Dependency jars index: binary class -> (jar path, zip entry name)
    print("[scan] indexing dependency jars...", flush=True)
    jar_index = {}
    jar_pkg = defaultdict(set)
    if os.path.isdir(JAR_DIR):
        for jf in sorted(os.listdir(JAR_DIR)):
            if not jf.endswith(".jar"):
                continue
            p = os.path.join(JAR_DIR, jf)
            try:
                with zipfile.ZipFile(p) as z:
                    for name in z.namelist():
                        if not (name.endswith(".class") and "/" in name):
                            continue
                        binary = name[:-6]
                        if binary == "module-info" or binary.endswith("/package-info"):
                            continue
                        if binary not in jar_index:
                            jar_index[binary] = (p, name)
                        if "$" not in binary:
                            pkg = binary.rsplit("/", 1)[0].replace("/", ".")
                            jar_pkg[pkg].add(binary.rsplit("/", 1)[1])
            except zipfile.BadZipFile:
                print(f"warning: bad jar {jf}", file=sys.stderr)
    print(f"[scan] dependency classes indexed: {len(jar_index)}", flush=True)

    # 3) Scan sources: imports, FQN java.*, wildcard package identifiers
    source_files = []
    for m in MODULES:
        root = os.path.join(SB, "spring-boot-project", m, "src", "main", "java")
        for dp, _, fns in os.walk(root):
            for fn in fns:
                if fn.endswith(".java"):
                    source_files.append(os.path.join(dp, fn))
    source_files.sort()
    print(f"[scan] source files: {len(source_files)}", flush=True)

    jdk_needed = set()
    ext_needed = set()
    raw_jdk_refs = set()
    external_static_classes = set()

    for path in source_files:
        try:
            text = open(path, encoding="utf-8", errors="ignore").read()
        except OSError:
            continue
        idents = set(IDENT_RE.findall(text))
        # 显式/按需 import
        for m in IMPORT_RE.finditer(text):
            is_static = bool(m.group(1))
            name = m.group(2)
            if is_static:
                # static import 的 owner 类（到最后一个 . 之前）
                owner = name.rsplit(".", 1)[0] if "*" in name else name.rsplit(".", 1)[0] if "." in name else name
                binary = owner.replace(".", "/")
                if binary in jdk_index:
                    jdk_needed.add(binary)
                elif binary in jar_index:
                    ext_needed.add(binary)
                continue
            if name.endswith(".*"):
                pkg = name[:-2]
                if pkg in jdk_pkg:
                    for ident in idents:
                        if ident in jdk_pkg[pkg]:
                            jdk_needed.add(pkg.replace(".", "/") + "/" + ident)
                elif pkg in jar_pkg:
                    for ident in idents:
                        if ident in jar_pkg[pkg]:
                            ext_needed.add(pkg.replace(".", "/") + "/" + ident)
                continue
            binary = name.replace(".", "/")
            if binary in jdk_index:
                jdk_needed.add(binary)
            elif binary in jar_index:
                ext_needed.add(binary)
            elif name.startswith("java."):
                jdk_needed.add(binary)
        # java.lang 隐式导入 + 显式全限定 java.* 引用
        for ident in idents:
            full = "java/lang/" + ident
            if full in jdk_index:
                jdk_needed.add(full)
        for fq in FQN_RE.findall(text):
            binary = fq.replace(".", "/")
            if binary in jdk_index:
                jdk_needed.add(binary)
        # java.lang.reflect.Method 这类被 FQN 正则截短的嵌套/成员再补全一次
        for m in re.finditer(r"\bjava(?:\.[a-z_][A-Za-z0-9_]*)*\.[A-Z][A-Za-z0-9_$]*(?:\.[A-Z][A-Za-z0-9_$]*)+", text):
            parts = m.group(0).split(".")
            for cut in range(len(parts), 1, -1):
                cand = "/".join(parts[:cut])
                if cand in jdk_index:
                    jdk_needed.add(cand)
                    break

    raw_jdk_refs = set(jdk_needed)
    print(f"[scan] direct JDK refs: {len(raw_jdk_refs)}, direct external classes: {len(ext_needed)}", flush=True)

    # 4) 闭包：外部 jar 类的签名/常量池类型 -> JDK/外部依赖；JDK 类的闭包
    zip_cache = {}

    def read_entry(kind, key):
        if kind == "jdk":
            p, name, _ = jdk_index[key]
        else:
            p, name = jar_index[key]
        z = zip_cache.get(p)
        if z is None:
            z = zipfile.ZipFile(p)
            zip_cache[p] = z
        return z.read(name)

    # 外部依赖类的 JDK 引用（只展开直接从源码导入/通配命中的外部类，
    # 以及它们的父类/接口/签名引用到的外部类，限制规模避免扫全量 jar 图）
    ext_queue = deque(sorted(ext_needed))
    ext_seen = set()
    while ext_queue and len(ext_seen) < 20000:
        cls = ext_queue.popleft()
        if cls in ext_seen or cls not in jar_index:
            continue
        ext_seen.add(cls)
        try:
            data = read_entry("jar", cls)
        except Exception:
            continue
        for ref in class_refs_from_bytes(data):
            if ref in jdk_index:
                jdk_needed.add(ref)

    jdk_queue = deque(sorted(jdk_needed))
    jdk_seen = set()
    while jdk_queue:
        cls = jdk_queue.popleft()
        if cls in jdk_seen or cls not in jdk_index:
            continue
        jdk_seen.add(cls)
        try:
            data = read_entry("jdk", cls)
        except Exception:
            continue
        for ref in class_refs_from_bytes(data):
            if ref in jdk_index and ref not in jdk_seen:
                jdk_needed.add(ref)
                jdk_queue.append(ref)

    for z in zip_cache.values():
        try:
            z.close()
        except Exception:
            pass

    missing = sorted(c for c in jdk_needed if c not in jdk_index)
    resolved = sorted(c for c in jdk_needed if c in jdk_index)
    print(f"[scan] external closure: {len(ext_seen)}, JDK closure: {len(resolved)} (missing {len(missing)})", flush=True)

    # 5) 写出裁剪 JDK 视图
    if os.path.isdir(OUT_DIR):
        shutil.rmtree(OUT_DIR)
    os.makedirs(OUT_DIR)
    jmod_zip = {}
    by_mod = Counter()
    manifest_lines = []
    for binary in resolved:
        p, name, mod = jdk_index[binary]
        z = jmod_zip.get(p)
        if z is None:
            z = zipfile.ZipFile(p)
            jmod_zip[p] = z
        dst = os.path.join(OUT_DIR, *binary.split("/")) + ".class"
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        with open(dst, "wb") as f:
            f.write(z.read(name))
        by_mod[mod] += 1
        manifest_lines.append(f"{binary}\t{mod}")
    for z in jmod_zip.values():
        z.close()
    with open(MANIFEST, "w", encoding="utf-8", newline="\n") as f:
        f.write("# pruned JDK17 view for Spring Boot 3.0.13 core modules\n")
        f.write(f"# source_files={len(source_files)} direct_jdk_refs={len(raw_jdk_refs)} "
                f"closure_jdk_classes={len(resolved)} external_classes_scanned={len(ext_seen)}\n")
        f.write("\n".join(manifest_lines) + "\n")

    print(f"[scan] wrote {len(resolved)} classes to {OUT_DIR}", flush=True)
    print("[scan] per jdk module:", ", ".join(f"{k}={v}" for k, v in sorted(by_mod.items())))
    # 供报告脚本读取的摘要
    summary_path = os.path.join(ROOT, "build", "deps", "jdk17-scan-summary.txt")
    with open(summary_path, "w", encoding="utf-8", newline="\n") as f:
        f.write(f"source_files={len(source_files)}\n")
        f.write(f"direct_jdk_refs={len(raw_jdk_refs)}\n")
        f.write(f"closure_jdk_classes={len(resolved)}\n")
        f.write(f"jdk_modules={len(by_mod)}\n")
        f.write(f"external_classes_scanned={len(ext_seen)}\n")
        f.write(f"missing_jdk_classes={len(missing)}\n")
    return 0


if __name__ == "__main__":
    sys.exit(main())