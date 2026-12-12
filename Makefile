# mc26-one -- Qt6 原生 Minecraft 启动器（C++26 + Qt6 Widgets）
# 目标平台: Debian 14+ / Fedora 45 / Arch（GCC 16.2+）；macOS 分支（Mac-os）用 Homebrew GCC 16
#   make           编译 build/mc263-qt
#   make check     核心单测 + C++ 下载器自测（全部离线）
#   make smoke     offscreen 启动一次并截图，确认 UI 能起来
#   make rpm       调 packaging/build-rpm.sh 打 rpm
#   make arch      调 packaging/build-arch.sh 打 pacman 包（PKGBUILD，不走 AUR）
#   make deb       调 packaging/build-deb.sh 打 .deb（Ubuntu 26.04+ / Debian 13+）
#   make info      显示编译器 / Qt6 状态

#   make compile-db 重新生成 compile_commands.json（换发行版/机器后跑一次）

# 默认 GCC 16（三分支统一基线）；环境变量 / 命令行仍可覆盖，例如 CXX=clang++ make（仅兼容验证）
CXX      ?= g++
STD      := -std=c++26
# 标准自检：编译器不接受 -std=c++26 时给出中文提示，而不是让用户看一堆模板报错
ifeq ($(shell echo 'int main(){}' | $(CXX) $(STD) -x c++ -fsyntax-only - >/dev/null 2>&1 && echo ok),)
$(error 当前编译器 $(CXX) 不支持 -std=c++26；本项目基线为 Debian 14 / GCC 16.2+（libstdc++ 16）。用 make info 查看版本)
endif
OPT      ?= -O2
WARN     := -Wall -Wextra -Wpedantic
INCLUDES := -Iinclude
COMMON   := $(STD) $(OPT) $(WARN) $(INCLUDES)

# 体积优先：GCC 基线用 -Os，测试仍用 -O2；CXX=clang++ 时退回 -Oz（仅兼容验证）
APP_OPT      ?= $(if $(findstring clang,$(CXX)),-Oz,-Os)
APP_SECTIONS := -ffunction-sections -fdata-sections -fvisibility=hidden -fvisibility-inlines-hidden
APP_COMMON   := $(STD) $(APP_OPT) $(WARN) $(INCLUDES) $(APP_SECTIONS)

# clang + lld 时启用 LTO / ICF；没有 lld 就退回普通链接，避免新增强制依赖
# GCC 基线固定 -flto + gc-sections + strip（三分支同一套参数）
LLD := $(shell command -v ld.lld 2>/dev/null)
ifeq ($(findstring clang,$(CXX)),clang)
  ifneq ($(LLD),)
    APP_LDFLAGS := -flto -fuse-ld=lld -Wl,--icf=all
  else
    APP_LDFLAGS :=
  endif
else
  APP_LDFLAGS := -flto
endif
APP_LDFLAGS += -Wl,--gc-sections -Wl,--as-needed -Wl,-z,pack-relative-relocs -s

BUILD     := build
DIST      := dist
QT_APP        := $(BUILD)/mc263-qt
CORE_TEST     := $(BUILD)/core-test
DOWNLOAD_TEST := $(BUILD)/downloader-test
HEADERS       := $(wildcard include/*.hpp)

# Qt6 参数优先走 pkg-config；没有 pkg-config 时退回 Qt 自带的 qtpaths6 / qmake6
# （Debian 的 qt6-base-dev 依赖 qmake6/qtpaths6，却不依赖 pkg-config，
#   只查 pkg-config 会把“Qt 装好了”误报成“未找到 Qt6 开发包”）
PKG_CONFIG ?= pkg-config
ifeq ($(shell command -v $(PKG_CONFIG) 2>/dev/null),)
  QT6_HDR    := $(shell qtpaths6 --query QT_INSTALL_HEADERS 2>/dev/null)
  QT6_LIBDIR := $(shell qtpaths6 --query QT_INSTALL_LIBS 2>/dev/null)
  ifeq ($(QT6_HDR),)
    QT6_HDR    := $(shell qmake6 -query QT_INSTALL_HEADERS 2>/dev/null)
    QT6_LIBDIR := $(shell qmake6 -query QT_INSTALL_LIBS 2>/dev/null)
  endif
  ifneq ($(QT6_HDR),)
    QT6_CFLAGS := -I$(QT6_HDR)/QtWidgets -I$(QT6_HDR)/QtGui -I$(QT6_HDR)/QtCore \
                  -I$(QT6_HDR) -DQT_WIDGETS_LIB -DQT_GUI_LIB -DQT_CORE_LIB
    QT6_LIBS   := -L$(QT6_LIBDIR) -lQt6Widgets -lQt6Gui -lQt6Core
  endif
else
  QT6_CFLAGS := $(shell $(PKG_CONFIG) --cflags Qt6Widgets 2>/dev/null)
  QT6_LIBS   := $(shell $(PKG_CONFIG) --libs Qt6Widgets 2>/dev/null)
endif

ifeq ($(QT6_LIBS),)
$(warning 未找到 Qt6 开发包；Fedora: sudo dnf install qt6-qtbase-devel / openSUSE: sudo zypper install qt6-qtbase-devel / Debian: sudo apt install qt6-base-dev)
endif

.PHONY: all check smoke qt rpm arch deb compile-db info clean help

all: $(QT_APP)

# Qt6 启动器：无 Q_OBJECT / 无需 moc，单个 ELF
$(QT_APP): src/mc263_qt.cpp $(HEADERS)
	@mkdir -p $(BUILD)
	$(CXX) $(APP_COMMON) $(APP_LDFLAGS) -pthread -fPIC $(QT6_CFLAGS) $< -o $@ $(QT6_LIBS)

# 核心逻辑离线单测（不依赖 Qt）
$(CORE_TEST): tests/core_test.cpp $(HEADERS)
	@mkdir -p $(BUILD)
	$(CXX) $(COMMON) -pthread $< -o $@

# 下载核心测试 CLI（离线 mock CDN；不依赖 Qt）
$(DOWNLOAD_TEST): tests/downloader_test.cpp $(HEADERS)
	@mkdir -p $(BUILD)
	$(CXX) $(COMMON) -pthread $< -o $@

qt: all
	@printf '已构建 %s；直接运行，或 QT_QPA_PLATFORM=offscreen %s 做冒烟测试\n' '$(QT_APP)' '$(QT_APP)'

check: $(CORE_TEST) $(DOWNLOAD_TEST)
	$(CORE_TEST)
	bash tests/downloader_test.sh

# 冒烟：offscreen 起一次 UI 并截图，确认窗口能构造、首屏能绘制
smoke: $(QT_APP)
	@mkdir -p $(BUILD)
	QT_QPA_PLATFORM=offscreen MC263_SHOT=$(BUILD)/smoke.png timeout 30 $(QT_APP)
	@test -s $(BUILD)/smoke.png
	@printf 'smoke: %s\n' '$(BUILD)/smoke.png'

rpm: all
	bash packaging/build-rpm.sh

arch:
	bash packaging/build-arch.sh $(ARCH_ARGS)

deb: all
	bash packaging/build-deb.sh

compile-db:
	@CXX="$(CXX)" python3 tools/gen_compile_db.py

info:
	@$(CXX) --version | head -1
	@printf '标准      : %s\n' '$(STD)'
	@printf '应用优化  : %s\n' '$(APP_OPT)'
	@printf '链接参数  : %s\n' '$(APP_LDFLAGS)'
	@printf 'Qt6       : %s\n' '$(if $(QT6_LIBS),可用,缺 qt6-qtbase-devel)'
	@printf 'qt app    : %s\n' '$(QT_APP)'
	@printf '沙箱根    : %s (MC263_SANDBOX_ROOT 可覆盖)\n' '$(abspath .)'

clean:
	rm -rf $(BUILD) $(DIST)

help:
	@printf '目标: all / check / smoke / rpm / arch / deb / compile-db / info / clean\n'
	@printf '  make              编译 Qt6 启动器 build/mc263-qt（默认 g++ / GCC 16）\n'
	@printf '  make check        核心单测 + C++ 下载器（mock CDN）自测\n'
	@printf '  make smoke        offscreen 启动并截图 build/smoke.png\n'
	@printf '  make rpm          调 packaging/build-rpm.sh 打 rpm\n'
	@printf '  make arch [ARCH_ARGS=--nodeps]  打 pacman 包（源码构建，不走 AUR）\n'
	@printf '  make deb          打 .deb（Ubuntu 26.04+ / Debian 13+）\n'
	@printf '  make compile-db   重新生成 compile_commands.json（VSCode/clangd 用）\n'
	@printf '  make clean        删除 build/ 与 dist/\n'
	@printf '变量: CXX=clang++|g++ 换编译器；APP_OPT=-Oz 调体积；MC263_SANDBOX_ROOT=<dir> 改沙箱根\n'

