# Minecraft 26.3 Linux 启动器
---

## -1. 不支持Linux mint22.3及其多个桌面版本

**如果你在使用Linux mint22.3** 请转向beta的mint27或者Debian-testing 以继续个人的日常使用//它们能完全胜任这一点
我认为mint**不应该纳入主流的支持范围**，这里也**没有对于Ubuntu的发版**

### -1.1 支持Kali 但不一定完全能运行
如果你是一个真正使用的Kali用户，请怀疑自己为什么会读这个破项目的README
//好吧你赢了
//嘉豪你开心了吧，去动更简单的Arch Linux啊

---
## 0. 免责说明
预编译包的支持范围本仓库有3个分支，手动更改的README不一定准确，所以每个分支对应的README各不相同，请阅读各自的README

本分支核心为 **c#和c++后段** ：

---

> 许可 [LICENSE](LICENSE)


```
mc263-core               ← C++26 核心（下载 / 校验 / 启动参数 / Modrinth，无 GUI 依赖）
ui/…/mc263.dll           ← C# + Avalonia 12 界面（只负责显示与交互，需要 .NET 11 运行时）
minecraft/               ← 游戏目录（首次运行自动建，可在设置里改）
.mc263/
└── config.json          版本 / 内存 / Java / 镜像 / 组件（改完即存）
```

---

## 1. 安装

官方支持 **Fedora 44/45**。

编译基线为 **ISO C++26 / GCC 16.2**：默认 `make` 走 `g++`
`CXX=clang++ make` 半支持
界面是 **C# + Avalonia 12**，构建需要 **.NET 11 SDK**（`dotnet --list-sdks` 能查到即可，
Fedora 用 `sudo dnf install dotnet-sdk-11.0`），运行需要 .NET 11 运行时；不再依赖 Qt。

 ---


## 2. 仓库结构

```
mc26-one/
├── Makefile                    all / run / check / smoke / publish / info / clean
├── README.md
├── install.sh                  一键安装（pacman / deb / rpm / ELF 自动选择 + 摘要校验）
├── include/
│   ├── result.hpp              统一错误返回类型（Status / Result<T>，std::expected）
│   ├── launcher_core.hpp       布局 / 配置 / Java 探测 / 兼容性 / 启动 / meminfo / 版本隔离 / 加载器 / 目录扫描
│   ├── download.hpp            curl 下载后端 + SHA1 + 并发池 + 取消/校验探测
│   ├── modrinth.hpp            Modrinth 搜索 / 版本 / 下载（公开 API，无需 key）
│   ├── mini_json.hpp           JSON 解析与生成
│   ├── mini_zip.hpp            ZIP 读取（扫 natives）
│   ├── safe_path.hpp           路径守卫（黑名单 + 沙箱根 + 符号链接逃逸防护）
│   └── fs_util.hpp             目录 / 文件 / 环境变量小工具
├── src/
│   └── mc263_core.cpp          C++ 核心后端（JSON 行协议：state / install / prepare-launch /
│                               check / dirs / mods …，供 C# 界面调用）
├── ui/                         C# + Avalonia 12 界面（纯代码，无 XAML）
│   ├── mc263.csproj            net11.0 / Avalonia 12.2.1
│   ├── Core.cs                 调 mc263-core 的客户端（按行读 JSON、取消=杀进程树）
│   ├── Store.cs                全局状态（config / 版本 / Java / 资源）
│   ├── MainWindow.cs           七页壳 + 底栏
│   ├── LaunchPage.cs           启动游戏（版本 / Java / 内存 / 显示 / 日志 / 崩溃摘要）
│   ├── DownloadPage.cs         下载游戏（版本清单 / 加载器 / 进度 / 取消）
│   ├── ModrinthPage.cs         资源下载（Mod / 资源包 / 光影，前置自动解析）
│   ├── VersionsPage.cs         版本管理（切换 / 校验补全 / 装加载器 / 删到回收站）
│   ├── DirsPage.cs             游戏目录（扫描 / 切换 / 打开）
│   ├── ResourcesPage.cs        资源（启用切换 / 回收站还原）
│   └── SettingsPage.cs         设置 + 兼容性检查 + 关于
├── packaging/
│   ├── PKGBUILD                Arch 包模板（主线，源码构建）
│   ├── build-arch.sh           源码包 → PKGBUILD → makepkg → 校验 → 冒烟
│   ├── make-source.sh          生成 dist/mc263-<版本>.tar.gz（PKGBUILD 的 source）
│   ├── make-repo-arch.sh       用 repo-add 生成自建 pacman 仓库
│   ├── mc263.metainfo.xml      AppStream 元数据（GNOME Software / KDE Discover）
│   ├── mc263.spec              rpm spec（预编译产物；build-rpm.sh 用）
│   ├── mc263-source.spec       rpm spec（源码构建；COPR / OBS 用）
│   ├── make-srcrpm.sh          生成 dist/mc263-<ver>-8.src.rpm → copr-cli build
│   ├── build-rpm.sh            编核心 + publish 界面 → rpmbuild → dist/*.rpm + SHA256SUMS
│   │                           （默认依赖 dotnet-runtime-11.0；--self-contained 把运行时打进包）
│   ├── build-deb.sh            make → 暂存树 → dpkg-deb → dist/deb/*.deb + SHA256SUMS
│   ├── mc263.desktop           应用菜单项（Exec=mc263）
│   └── mc263.svg               图标
└── tests/
    ├── core_test.cpp           196 项核心单测
    ├── downloader_test.cpp     C++ 下载器测试 CLI
    ├── downloader_test.sh      下载器 + mock CDN 自测（15 项）
    ├── mock_cdn.py             离线模拟 Mojang 下载端点（真实 SHA1）
    └── probe_endpoints.py      真实端点诊断
```

---

## 2.1 界面与核心的分工

界面（`ui/`，C# + Avalonia）不再直接碰下载和启动逻辑，所有动作都交给核心后端
`build/mc263-core`：界面起一个子进程、按行读 JSON，长任务（下载）先收 `progress` 事件、
最后一行是结果。这样 `launcher_core.hpp` / `download.hpp` / `modrinth.hpp` 与它们的
196 项单测原样保留，界面层坏了也不会影响核心正确性。

```zsh
make                  # 核心 + 界面
make run              # 起窗口
make check            # 196 项核心单测 + 15 项下载器自测（离线）
make smoke            # 离屏渲染首屏 → build/smoke.png
make publish          # dotnet publish 到 build/ui/（Release）
make rpm              # 打 rpm：界面 + 核心 + 解包冒烟（约 8 MB，装完命令是 mc263）
```

rpm 的两种形态：默认**框架依赖**（包内只有界面与核心，`Requires: dotnet-runtime-11.0`，
Fedora 45 仓库自带，包约 8 MB）；`make rpm RPM_ARGS=--self-contained` 把 .NET 运行时打进包
（约 100 MB，Fedora 44 这类没有 .NET 11 的系统也能装）。包内布局：

```
/usr/bin/mc263                       入口脚本（设 MC263_CORE 再 exec）
/usr/lib64/mc263/                    界面（dotnet publish 输出）
/usr/libexec/mc263/mc263-core        C++ 核心
/usr/share/applications|icons|metainfo|licenses
```

想单独出图（截图 / 校对版式）：

```zsh
cd ui
dotnet run -- --export 1.png            # 首屏
dotnet run -- --export 2.png --page 5   # 第 6 页（参数是 0 起的页号）
```

`MC263_CORE=<路径>` 可指定核心位置；开发态默认找仓库里的 `build/mc263-core`。
C# 这层只在 `fedora` 与 `Mac-os` 分支上，`main` 不带。

---
暂时未开发

---

## 许可与法律声明

本项目源码采用 **AGPL-3.0-or-later**。

AGPLv3 在 GPLv3 之外多一条网络条款：修改本项目后若通过网络提供服务，需向访问者
提供修改后的源码；单纯运行游戏或调用第三方 API 不触发这条。

界面依赖 Avalonia 12（MIT）与 .NET（MIT），二者都与 AGPL-3.0 兼容；Avalonia 以
托管程序集形式随 `dotnet publish` 输出分发，不再有 Qt / LGPL 的随附义务。
`packaging/mc263.spec` 里的 `License` 仍为 `AGPL-3.0-or-later`。

本仓库**不包含** Minecraft 游戏文件、Java 运行时或任何 Mojang / Microsoft 版权素材。
下载器只从 Mojang 官方 CDN 或公共镜像获取公开资源文件，
下载到本地的游戏文件、Mojang Java 运行时与第三方库各自适用其原有许可。
