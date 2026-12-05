# mc263-source.spec -- 从源码构建的 rpm（给 COPR / OBS / 自建仓库用）
#
# 和 packaging/mc263.spec 的区别：
#   mc263.spec        打包预编译产物（本地快速出包，用户不需要编译环境）
#   mc263-source.spec 在 mock/chroot 里现编（COPR、OBS、官方构建都用这个）
#
# 产物：C#（Avalonia）界面 + C++26 核心 + 桌面项。
# 打包：
#   bash packaging/make-srcrpm.sh          # 生成 dist/mc263-26.3-8.fc45.src.rpm
#   copr-cli build cxc123/one-263-linux dist/mc263-26.3-8.fc45.src.rpm

%global mc263_version 26.3
%global debug_package %{nil}

# .NET 的 RID 必须和架构对上；别的架构自己加分支
%ifarch x86_64
%global mc263_rid linux-x64
%endif
%ifarch aarch64
%global mc263_rid linux-arm64
%endif
%{!?mc263_rid: %error 这个 spec 只写了 x86_64 / aarch64 的 RID，请补 %mc263_rid}

Name:           mc263
Version:        %{mc263_version}
Release:        8%{?dist}
Summary:        Minecraft 26.3 launcher (C# / Avalonia, Wayland-ready)
License:        AGPL-3.0-or-later
URL:            https://github.com/zzxwithbus19/one-263-linux
# 必须是具体架构：默认 noarch 会让 mock 构建失败（界面里的 apphost 与核心都是 ELF）
BuildArch:      %{?_arch}
Source0:        %{name}-%{version}.tar.gz

BuildRequires:  gcc-c++
BuildRequires:  make
BuildRequires:  python3
# %check 的 C++ 下载器测试会实际调用系统 curl
BuildRequires:  curl
BuildRequires:  zlib-devel
# 界面用 .NET 11 SDK 构建（dotnet publish 会从 NuGet 拉 Avalonia 12.2.1）
BuildRequires:  dotnet-sdk-11.0

Requires:       curl
Requires:       xdg-utils
Requires:       fontconfig
Requires:       dotnet-runtime-11.0

%description
Minecraft 26.3 的 Linux 原生启动器：界面用 C# + Avalonia 12 手写（不套 Electron、
不嵌浏览器），下载 / 校验 / 启动参数 / Modrinth 由同仓库的 C++26 核心负责，
两者通过 JSON 行协议通信。

- 下载游戏：Mojang 官方 CDN 或 bmclapi 镜像，多线程 + SHA1 校验 + 本地缓存
- Java 探测与版本闸门：扫描系统 Java 与 Mojang 运行时，不达标时拦住启动并给出下载入口
- 兼容性查验：架构、Java 版本、依赖库、natives、图形音频库、内存与磁盘逐项检查
- Mod 与加载器：搜索 Modrinth（可排序/过滤），安装 Fabric / Quilt / NeoForge 加载器
- 版本隔离：每个版本的存档与 Mod 独立存放，互不干扰
- 崩溃摘要：非 0 退出时把本次日志、latest.log、hs_err、crash-report 拼成一份报告

本包不包含任何 Mojang 游戏文件或 Java 运行时，也不提供账号认证；
首次使用请在「下载游戏」页获取。

%prep
%autosetup -n %{name}-%{version}

%build
# 核心（C++26）与界面（C#）分开编：核心只用 g++，界面走 dotnet publish
make %{?_smp_mflags} build/mc263-core
dotnet publish ui/mc263.csproj -c Release -r %{mc263_rid} --self-contained false \
    -p:DebugType=None -p:DebugSymbols=false -o publish --nologo -v q

%install
rm -rf %{buildroot}
install -d %{buildroot}%{_libdir}/mc263
cp -a publish/. %{buildroot}%{_libdir}/mc263/
install -D -m 0755 build/mc263-core %{buildroot}%{_libexecdir}/mc263/mc263-core
install -d %{buildroot}%{_bindir}
cat > %{buildroot}%{_bindir}/mc263 <<EOF
#!/bin/sh
# mc263 启动器入口。界面在 %{_libdir}/mc263，核心在 %{_libexecdir}/mc263；
# 两个路径在打包时写入（按架构 libdir 可能是 /usr/lib 或 /usr/lib64），别再手改。
MC263_CORE="\${MC263_CORE:-%{_libexecdir}/mc263/mc263-core}"
export MC263_CORE
exec %{_libdir}/mc263/mc263 "\$@"
EOF
chmod 0755 %{buildroot}%{_bindir}/mc263
install -D -m 0644 packaging/mc263.desktop      %{buildroot}%{_datadir}/applications/mc263.desktop
install -D -m 0644 packaging/mc263.svg          %{buildroot}%{_datadir}/icons/hicolor/scalable/apps/mc263.svg
install -D -m 0644 packaging/mc263.metainfo.xml %{buildroot}%{_datadir}/metainfo/mc263.metainfo.xml
install -D -m 0644 LICENSE                      %{buildroot}%{_datadir}/licenses/%{name}/LICENSE

%check
# 核心单测离线可跑；下载器自测走 mock CDN
make check

%files
%{_bindir}/mc263
%{_libdir}/mc263/
%{_libexecdir}/mc263/
%{_datadir}/applications/mc263.desktop
%{_datadir}/icons/hicolor/scalable/apps/mc263.svg
%{_datadir}/metainfo/mc263.metainfo.xml
%license %{_datadir}/licenses/%{name}/LICENSE

%changelog
* Fri Dec 04 2026 mc263 <mc263@users.noreply.github.com> - %{mc263_version}-8
- 界面换成 C# + Avalonia 12，下载 / 启动由 C++26 核心经 JSON 行协议提供
- 包内新增 /usr/libexec/mc263/mc263-core 与 dotnet-runtime-11.0 依赖

* Tue Nov 17 2026 mc263 <mc263@users.noreply.github.com> - %{mc263_version}-7
- 下载器改为进程内 C++ 实现，移除运行时 python3 依赖，显式依赖 curl

* Tue Nov 17 2026 mc263 <mc263@users.noreply.github.com> - %{mc263_version}-6
- 同步 main：加载器区域置顶、版本隔离提示、Mod 关键词自动补全

* Sat Nov 07 2026 mc263 <mc263@users.noreply.github.com> - %{mc263_version}-1
- Qt6 native launcher (Wayland-first), built from source
