#!/usr/bin/env python3
"""生成 compile_commands.json（给 VS Code C/C++ 扩展 / clangd 用）。

Qt 的头文件路径在不同发行版不一样：
  Ubuntu/Debian  /usr/include/x86_64-linux-gnu/qt6
  Fedora/Arch    /usr/include/qt6
所以不要手写或提交带绝对路径的 compile_commands.json，构建前跑一次：
  make compile-db
"""
import json
import os
import shlex
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def _run(cmd):
    try:
        return subprocess.run(cmd, capture_output=True, text=True, check=True).stdout
    except (OSError, subprocess.CalledProcessError):
        return None


def qt_cflags():
    """Qt6 头文件参数：优先 pkg-config，没有就退回 qtpaths6 / qmake6。

    Debian 的 qt6-base-dev 依赖 qmake6/qtpaths6，却不依赖 pkg-config；
    只试 pkg-config 会把“Qt 已装好”误报成“找不到 Qt6Widgets”。
    """
    out = _run(["pkg-config", "--cflags", "Qt6Widgets"])
    if out is not None:
        return shlex.split(out)

    hdr = None
    for tool, args in (("qtpaths6", ["--query", "QT_INSTALL_HEADERS"]),
                       ("qmake6", ["-query", "QT_INSTALL_HEADERS"])):
        out = _run([tool, *args])
        if out and out.strip():
            hdr = out.strip()
            break
    if hdr is None:
        sys.exit("错误: 找不到 Qt6 开发包（Fedora: sudo dnf install qt6-qtbase-devel / "
                 "openSUSE: sudo zypper install qt6-qtbase-devel / "
                 "Debian: sudo apt install qt6-base-dev）")
    return [
        f"-I{hdr}/QtWidgets", f"-I{hdr}/QtGui", f"-I{hdr}/QtCore", f"-I{hdr}",
        "-DQT_WIDGETS_LIB", "-DQT_GUI_LIB", "-DQT_CORE_LIB",
    ]


def main():
    cxx = os.environ.get("CXX", "g++")
    qt = qt_cflags()
    common = ["-std=c++26", "-O2", "-Wall", "-Wextra", "-Wpedantic", "-Iinclude"]

    entries = [
        {
            "file": os.path.join(ROOT, "src/mc263_qt.cpp"),
            "arguments": [cxx, *common, "-rdynamic", "-pthread", "-fPIC",
                          *qt, os.path.join(ROOT, "src/mc263_qt.cpp"),
                          "-o", os.path.join(ROOT, "build/mc263-qt")],
            "directory": ROOT,
            "output": os.path.join(ROOT, "build/mc263-qt"),
        },
        {
            "file": os.path.join(ROOT, "tests/core_test.cpp"),
            "arguments": [cxx, *common, "-pthread",
                          os.path.join(ROOT, "tests/core_test.cpp"),
                          "-o", os.path.join(ROOT, "build/core-test")],
            "directory": ROOT,
            "output": os.path.join(ROOT, "build/core-test"),
        },
        {
            "file": os.path.join(ROOT, "tests/downloader_test.cpp"),
            "arguments": [cxx, *common, "-pthread",
                          os.path.join(ROOT, "tests/downloader_test.cpp"),
                          "-o", os.path.join(ROOT, "build/downloader-test")],
            "directory": ROOT,
            "output": os.path.join(ROOT, "build/downloader-test"),
        },
    ]

    path = os.path.join(ROOT, "compile_commands.json")
    with open(path, "w", encoding="utf-8") as f:
        json.dump(entries, f, ensure_ascii=False, indent=2)
        f.write("\n")
    print(f"已写入 {path}")
    for e in entries:
        print(f"  {os.path.relpath(e['file'], ROOT)}")


if __name__ == "__main__":
    main()
