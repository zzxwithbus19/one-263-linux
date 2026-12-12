# 单个可执行文件的Linux启动器！

---

## -1. 不支持Linux mint22.3及其多个桌面版本

**如果你在使用Linux mint22.3** 请转向beta的mint27或者Debian-testing 以继续个人的日常使用//它们能完全胜任这一点
我认为mint**不应该纳入主流的支持范围**，这里也**没有对于Ubuntu的发版**

### -1.1 支持Kali 但不一定完全能运行
如果你是一个真正使用的Kali用户，请怀疑自己为什么会读这个破项目的README
//好吧你赢了
//嘉豪你开心了吧，去动更简单的Arch Linux啊

---


##### 许可：AGPL-3.0-or-later [LICENSE](LICENSE)

在Linux上的**Wayland**应用  ( Kde palasma,Gnome等默认主流显示协议)

这是ELF可执行文件的行为
``` 
mc263-qt                 ← 唯一可执行文件（约 700k）
minecraft/               ← 游戏目录（首次运行自动建立）
.mc263/
└── config.json          ← 组件配置选项
```

---

## 0. 免责说明
预编译包的支持范围本仓库有3个分支，手动更改的README不一定准确，所以每个分支对应的README各不相同，请阅读各自的README

本分支核心为 **Qt 6.11及以上版本的图形界面** ：

---


## 1. 项目说明
支持 **Debian 14 (testing/sid)、Arch Linux及其衍生发行版**。

编译基线为GCC,Clang不做官方支持(虽然说可用)

### 1.1 快捷安装预编译包

``` zsh 
//之所以显示zsh是因为我不用bash
//如果你在用bash或dash,则我不会确认你的稳定性
//该命令由Ai给出
curl -fsSLO https://raw.githubusercontent.com/zzxwithbus19/one-263-linux/main/install.sh
bash ./install.sh        
```

脚本用 **** 写，不要用 `./install.sh`（下载来的文件没有可执行位）
//Kali 等系统的 `/bin/sh` 是 dash，会直接语法报错
//脚本里会先做一次 shell 检查

### 1.2 免安装 ELF（约1M）

`mc263-qt` 是单独一个二进制，需要前置运行时

```sh
sudo pacman -S qt6-base qt6-wayland  //Arch Linux
```

> 有Qt6的其它发行版也能这么跑；为了维护方便，请使用对应发行版的完整打包

---

## 2. 仓库结构

```
one-263-linux/
├── Makefile                    all / check / rpm / arch / deb / info / clean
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
│   └── mc263_qt.cpp            Qt6 主窗口（6 页，进程内 C++ 下载器）
├── packaging/
│   ├── PKGBUILD                Arch 包模板（主线，源码构建）
│   ├── build-arch.sh           源码包 → PKGBUILD → makepkg → 校验 → 冒烟
│   ├── make-source.sh          生成 dist/mc263-<版本>.tar.gz（PKGBUILD 的 source）
│   ├── make-repo-arch.sh       用 repo-add 生成自建 pacman 仓库
│   ├── mc263.metainfo.xml      AppStream 元数据（GNOME Software / KDE Discover）
│   ├── mc263.spec              rpm spec（参考；完整线与 COPR 在 fedora 分支）
│   ├── build-rpm.sh            make → rpmbuild → dist/*.rpm + 独立 ELF + SHA256SUMS
│   ├── build-deb.sh            make → 暂存树 → dpkg-deb → dist/deb/*.deb + SHA256SUMS
│   ├── mc263.desktop           应用菜单项（Exec=mc263-qt）
│   └── mc263.svg               图标
└── tests/
    ├── core_test.cpp           196 项核心单测
    ├── downloader_test.cpp     C++ 下载器测试 CLI
    ├── downloader_test.sh      下载器 + mock CDN 自测（15 项）
    ├── mock_cdn.py             离线模拟 Mojang 下载端点（真实 SHA1）
    └── probe_endpoints.py      真实端点诊断
```

---

#### 3. 如果你是一个Linux小白，在开启程序时会弹出下载Java的页面，请不要惊慌，打开你的konsole按照给予的命令操作

---

## 4. 许可与法律声明

本项目源码采用 **AGPL-3.0-or-later**。

AGPLv3 在 GPLv3 之外多一条网络条款：修改本项目后若通过网络提供服务，需向访问者
提供修改后的源码；单纯运行游戏或调用第三方 API 不触发这条。

Qt6 为 `LGPL-3.0-only OR GPL-3.0-only WITH Qt-GPL-exception-1.0`，本项目按
**LGPL-3.0-only** 动态链接使用：LGPL-3.0 与 AGPL-3.0 兼容，Qt 代码本体仍按 LGPL。
分发二进制时需随附 LGPL-3.0 文本、声明使用了 Qt、保持动态链接以便替换 Qt 库，
并提供 Qt 源码获取途径。`mc263.spec` 的 `License` 为 `AGPL-3.0-or-later`（不含 Qt 代码本体）。

本仓库**不包含** Minecraft 游戏文件、Java 运行时或任何 Mojang / Microsoft 版权素材。
下载器只从 Mojang 官方 CDN 或公共镜像获取公开资源文件，
下载到本地的游戏文件、Mojang Java 运行时与第三方库各自适用其原有许可。
