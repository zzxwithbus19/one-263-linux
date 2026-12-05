# mc26-one -- Linux 原生 Minecraft 启动器（C# 界面 + C++26 核心）
# 界面：ui/  C# + Avalonia 12（纯代码，无 XAML），只负责显示与交互
# 核心：src/mc263_core.cpp  header-only 的 launcher_core / download / modrinth，
#       编成 build/mc263-core，界面通过 JSON 行协议调用它（核心的 196 项单测原样保留）
# 目标平台: Debian 14+ / Fedora 44|45 / Arch（GCC 16.2+，.NET 11 SDK）；macOS 分支（Mac-os）用 Homebrew GCC 16
#   make           编译 build/mc263-core，并 dotnet build 出 ui/bin/Debug/net11.0/mc263.dll
#   make run       跑起界面（自动把 MC263_CORE 指到 build/mc263-core）
#   make check     核心单测 + C++ 下载器自测（全部离线）
#   make smoke     离屏渲染主窗口首屏并截图 build/smoke.png，确认界面能起来、能连上核心
#   make publish   dotnet publish 出 build/ui/（Release，依赖机器上的 .NET 11 运行时）
#   make rpm/arch/deb  打包（见下方说明）
#   make info      显示编译器 / .NET 状态
#   make compile-db 重新生成 compile_commands.json（换发行版/机器后跑一次）

# 默认 GCC 16；环境变量 / 命令行仍可覆盖，例如 CXX=clang++ make（仅兼容验证）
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
CORE_OPT      := $(if $(findstring clang,$(CXX)),-Oz,-Os)
CORE_SECTIONS := -ffunction-sections -fdata-sections
CORE_COMMON   := $(STD) $(CORE_OPT) $(WARN) $(INCLUDES) $(CORE_SECTIONS) -DMC263_WITH_ZLIB

LLD := $(shell command -v ld.lld 2>/dev/null)
ifeq ($(findstring clang,$(CXX)),clang)
  ifneq ($(LLD),)
    CORE_LDFLAGS := -flto -fuse-ld=lld -Wl,--icf=all
  else
    CORE_LDFLAGS :=
  endif
else
  CORE_LDFLAGS := -flto
endif
CORE_LDFLAGS += -Wl,--gc-sections -Wl,--as-needed -s

BUILD     := build
DIST      := dist
DOTNET    ?= dotnet
CORE_APP  := $(BUILD)/mc263-core
UI_DIR    := ui
UI_CFG    ?= Debug
UI_TFM    := net11.0
UI_APP    := $(UI_DIR)/bin/$(UI_CFG)/$(UI_TFM)/mc263.dll
UI_SRC    := $(wildcard $(UI_DIR)/*.cs) $(UI_DIR)/*.csproj
CORE_TEST     := $(BUILD)/core-test
DOWNLOAD_TEST := $(BUILD)/downloader-test
HEADERS       := $(wildcard include/*.hpp)

.PHONY: all check smoke run publish rpm arch deb compile-db info clean help

all: $(CORE_APP) $(UI_APP)

# 核心后端：单文件 + header-only 核心，无外部库（下载走系统 curl CLI）
$(CORE_APP): src/mc263_core.cpp $(HEADERS)
	@mkdir -p $(BUILD)
	$(CXX) $(CORE_COMMON) $(CORE_LDFLAGS) -rdynamic -pthread -fPIC $< -o $@ -lz

# 界面：C# + Avalonia；需要 .NET 11 SDK（dotnet --list-sdks 能查到即可）
$(UI_APP): $(UI_SRC)
	$(DOTNET) build $(UI_DIR)/mc263.csproj -c $(UI_CFG) --nologo -v q

run: all
	MC263_CORE=$(CURDIR)/$(CORE_APP) $(DOTNET) $(UI_APP)

# 核心逻辑离线单测（不依赖界面）
$(CORE_TEST): tests/core_test.cpp $(HEADERS)
	@mkdir -p $(BUILD)
	$(CXX) $(COMMON) -pthread $< -o $@

# 下载核心测试 CLI（离线 mock CDN；不依赖界面）
$(DOWNLOAD_TEST): tests/downloader_test.cpp $(HEADERS)
	@mkdir -p $(BUILD)
	$(CXX) $(COMMON) -pthread $< -o $@

check: $(CORE_TEST) $(DOWNLOAD_TEST)
	$(CORE_TEST)
	bash tests/downloader_test.sh

# 冒烟：离屏起一次界面并截图，确认窗口能构造、首屏能绘制、能连上核心读到状态
smoke: all
	@mkdir -p $(BUILD)
	MC263_CORE=$(CURDIR)/$(CORE_APP) timeout 120 $(DOTNET) $(UI_APP) --export $(BUILD)/smoke.png
	@test -s $(BUILD)/smoke.png
	@printf 'smoke: %s\n' '$(BUILD)/smoke.png'

publish: $(CORE_APP)
	$(DOTNET) publish $(UI_DIR)/mc263.csproj -c Release -o $(BUILD)/ui --nologo -v q
	@printf '已发布 %s/ui（连同 %s 一起分发；运行时需 .NET 11）\n' '$(BUILD)' '$(CORE_APP)'

# rpm 已迁到 C# 界面 + C++ 核心（packaging/build-rpm.sh）；deb / arch 仍是 Qt6 单 ELF 时代
rpm:
	bash packaging/build-rpm.sh $(RPM_ARGS)

arch deb:
	@printf 'make $@: 这条打包线还没迁到 C# 界面（packaging/*.sh 仍按 Qt6 单 ELF 写）。\n' >&2
	@printf '  先用 make publish 拿到 build/ui + build/mc263-core；rpm 已可用：make rpm。\n' >&2
	@exit 2

compile-db:
	@CXX="$(CXX)" python3 tools/gen_compile_db.py

info:
	@$(CXX) --version | head -1
	@printf '标准      : %s\n' '$(STD)'
	@printf '核心优化  : %s\n' '$(CORE_OPT)'
	@printf '核心链接  : %s\n' '$(CORE_LDFLAGS)'
	@printf '.NET SDK  : %s\n' '$(shell $(DOTNET) --version 2>/dev/null || echo 缺 dotnet-sdk-11.0)'
	@printf '核心      : %s\n' '$(CORE_APP)'
	@printf '界面      : %s\n' '$(UI_APP)'
	@printf '沙箱根    : %s (MC263_SANDBOX_ROOT 可覆盖)\n' '$(abspath .)'

clean:
	rm -rf $(BUILD) $(DIST) $(UI_DIR)/bin $(UI_DIR)/obj

help:
	@printf '目标: all / run / check / smoke / publish / rpm / arch / deb / compile-db / info / clean\n'
	@printf '  make              编译 build/mc263-core + 界面（默认 g++ / GCC 16，dotnet）\n'
	@printf '  make run          启动界面\n'
	@printf '  make check        核心单测 + C++ 下载器（mock CDN）自测\n'
	@printf '  make smoke        离屏渲染并截图 build/smoke.png\n'
	@printf '  make rpm [RPM_ARGS=--self-contained]  打 rpm（界面 + 核心 + 解包冒烟）\n'
	@printf '  make publish      dotnet publish 到 build/ui/\n'
	@printf '  make compile-db   重新生成 compile_commands.json（VSCode/clangd 用）\n'
	@printf '  make clean        删除 build/ dist/ 与 ui/bin ui/obj\n'
	@printf '变量: CXX=clang++|g++ 换编译器；DOTNET=… 指定 dotnet；MC263_CORE=<路径> 指定核心；MC263_SANDBOX_ROOT=<dir> 改沙箱根\n'
