# mc26-one -- Minecraft 启动器（C# + Avalonia 界面 + C++26 核心）
# 界面：ui/（dotnet build，纯托管代码，不需要 C++ 编译器）
# 核心：src/mc264_core.cpp + include/（要 GCC 16 / C++26；默认 g++-16，可用 CXX=… 覆盖）
# 目标平台: Debian 14+ / Fedora 44|45 / Arch；macOS 走 Mac-os 分支
#   make           编界面（默认目标）
#   make ui        同 make
#   make ui-run    跑界面（build/mc264-core 存在就自动接上）
#   make check     核心单测 + C++ 下载器自测（全部离线）
#   make info      显示编译器 / .NET 状态
#   make rpm       调 packaging/build-rpm.sh 打 rpm
#   make arch      调 packaging/build-arch.sh 打 pacman 包（PKGBUILD，不走 AUR）
#   make deb       调 packaging/build-deb.sh 打 .deb（Ubuntu 26.04+ / Debian 13+）

#   make compile-db 重新生成 compile_commands.json（换发行版/机器后跑一次）

# 默认 GCC 16：优先 g++-16（macOS Homebrew / Debian 版本化命名），没有则用 g++（Fedora/Arch 等系统默认即 GCC 16）
# Make 内置 CXX=g++ 属于 origin=default，?= 盖不掉，故 origin 为 default 时强制覆盖；环境/命令行仍可覆盖
GCC16    := $(shell command -v g++-16 2>/dev/null || echo g++)
CXX      ?= $(GCC16)
ifeq ($(origin CXX),default)
CXX      := $(GCC16)
endif
STD      := -std=c++26
OPT      ?= -O2
WARN     := -Wall -Wextra -Wpedantic
# Qt 6 头文件里有 C++26 的 `= delete("reason")`，Clang 会当成扩展警告刷屏
ifeq ($(findstring clang,$(CXX)),clang)
WARN     += -Wno-c++26-extensions
endif
INCLUDES := -Iinclude
COMMON   := $(STD) $(OPT) $(WARN) $(INCLUDES)

BUILD     := build
DIST      := dist
CORE_APP      := $(BUILD)/mc264-core
CORE_TEST     := $(BUILD)/core-test
DOWNLOAD_TEST := $(BUILD)/downloader-test
HEADERS       := $(wildcard include/*.hpp)

# 核心：单文件 + header-only 的 launcher_core / download / modrinth，下载走系统 curl CLI
CORE_OPT    ?= -Os
CORE_COMMON := $(STD) $(CORE_OPT) $(WARN) $(INCLUDES) -DMC264_WITH_ZLIB
# 链接参数分平台：--gc-sections / --as-needed / -s 是 ELF 那套，macOS 的 ld64 不认
ifeq ($(shell uname -s),Darwin)
  CORE_LDFLAGS := -Wl,-dead_strip
else
  CORE_LDFLAGS := -Wl,--gc-sections -Wl,--as-needed -s
endif

# C# 界面（ui/，Avalonia 12）：纯托管代码，只靠 .NET 11 SDK，不需要 C++ 编译器
DOTNET    ?= dotnet
UI_DIR    := ui
UI_TFM    := net11.0
UI_CFG    ?= Debug
UI_APP    := $(UI_DIR)/bin/$(UI_CFG)/$(UI_TFM)/mc264.dll
UI_SRC    := $(wildcard $(UI_DIR)/*.cs) $(UI_DIR)/mc264.csproj

.PHONY: all core check ui ui-run rpm arch deb compile-db info clean help

all: $(UI_APP)

# 核心后端 → build/mc264-core（界面通过 JSON 行协议调它）
$(CORE_APP): src/mc264_core.cpp $(HEADERS)
	@mkdir -p $(BUILD)
	$(CXX) $(CORE_COMMON) $(CORE_LDFLAGS) -pthread $< -o $@ -lz
	@printf '已构建 %s\n' '$(CORE_APP)'

core: $(CORE_APP)

# 核心逻辑离线单测（不依赖界面）
$(CORE_TEST): tests/core_test.cpp $(HEADERS)
	@mkdir -p $(BUILD)
	$(CXX) $(COMMON) -pthread $< -o $@

# 下载核心测试 CLI（离线 mock CDN；不依赖界面）
$(DOWNLOAD_TEST): tests/downloader_test.cpp $(HEADERS)
	@mkdir -p $(BUILD)
	$(CXX) $(COMMON) -pthread $< -o $@

# C# 界面：dotnet build；不碰 C++（核心还没编时界面照样能起来，只是读不到状态）
$(UI_APP): $(UI_SRC)
	$(DOTNET) build $(UI_DIR)/mc264.csproj -c $(UI_CFG) --nologo -v q

ui: $(UI_APP)

# 跑界面：核心存在就用 build/mc264-core，不存在把提示留给界面自己显示
ui-run: $(UI_APP)
	MC264_CORE=$(CURDIR)/$(BUILD)/mc264-core $(DOTNET) $(UI_APP)

check: $(CORE_TEST) $(DOWNLOAD_TEST)
	$(CORE_TEST)
	bash tests/downloader_test.sh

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
	@printf '.NET SDK  : %s\n' '$(shell $(DOTNET) --version 2>/dev/null || echo 缺 .NET 11 SDK)'
	@printf '界面      : %s\n' '$(UI_APP)'
	@printf '核心      : %s\n' '$(CORE_APP)'
	@printf '沙箱根    : %s (MC264_SANDBOX_ROOT 可覆盖)\n' '$(abspath .)'

clean:
	rm -rf $(BUILD) $(DIST) $(UI_DIR)/bin $(UI_DIR)/obj

help:
	@printf '目标: all / core / ui / ui-run / check / rpm / arch / deb / compile-db / info / clean\n'
	@printf '  make              = make ui（dotnet build 界面）\n'
	@printf '  make core         编核心 build/mc264-core（默认 g++-16；可用 CXX=… 覆盖）\n'
	@printf '  make ui           dotnet build 出界面 ui/bin/$(UI_CFG)/$(UI_TFM)/mc264.dll\n'
	@printf '  make ui-run       跑界面（MC264_CORE 指向 build/mc264-core）\n'
	@printf '  make check        核心单测 + C++ 下载器（mock CDN）自测\n'
	@printf '  make rpm          调 packaging/build-rpm.sh 打 rpm\n'
	@printf '  make arch [ARCH_ARGS=--nodeps]  打 pacman 包（源码构建，不走 AUR）\n'
	@printf '  make deb          打 .deb（Ubuntu 26.04+ / Debian 13+）\n'
	@printf '  make compile-db   重新生成 compile_commands.json（VSCode/clangd 用）\n'
	@printf '  make clean        删除 build/ dist/ 与 ui/bin ui/obj\n'
	@printf '变量: CXX=g++-16|g++|clang++ 换编译器；DOTNET=… 指定 dotnet；MC264_SANDBOX_ROOT=<dir> 改沙箱根\n'
