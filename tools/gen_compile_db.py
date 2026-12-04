#!/usr/bin/env python3
"""生成 compile_commands.json（给 VS Code C/C++ 扩展 / clangd 用）。

C++ 侧只有核心后端和两个单测，不再依赖任何 GUI 库；
不要提交带绝对路径的 compile_commands.json，构建前跑一次：
  make compile-db
"""
import json
import os

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def main():
    cxx = os.environ.get("CXX", "g++")
    common = ["-std=c++26", "-O2", "-Wall", "-Wextra", "-Wpedantic", "-Iinclude"]

    targets = [
        ("src/mc263_core.cpp", "build/mc263-core"),
        ("tests/core_test.cpp", "build/core-test"),
        ("tests/downloader_test.cpp", "build/downloader-test"),
    ]
    entries = []
    for src, out in targets:
        path = os.path.join(ROOT, src)
        output = os.path.join(ROOT, out)
        arguments = [cxx, *common, "-pthread", path, "-o", output]
        if src.startswith("src/"):
            arguments += ["-rdynamic", "-fPIC"]
        entries.append({
            "file": path,
            "arguments": arguments,
            "directory": ROOT,
            "output": output,
        })

    db = os.path.join(ROOT, "compile_commands.json")
    with open(db, "w", encoding="utf-8") as f:
        json.dump(entries, f, ensure_ascii=False, indent=2)
        f.write("\n")
    print(f"已写入 {db}")
    for e in entries:
        print(f"  {os.path.relpath(e['file'], ROOT)}")


if __name__ == "__main__":
    main()
