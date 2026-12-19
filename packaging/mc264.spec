# mc264.spec -- 预编译二进制的 rpm 封装（装包时不需要编译器 / SDK）
#
# 由 packaging/build-rpm.sh 调用：先把界面（dotnet publish 输出）打成 mc264-ui.tar.gz、
# 核心编译成 mc264-core，再 rpmbuild -bb。手工做法：
#   make build/mc264-core
#   dotnet publish ui/mc264.csproj -c Release -r linux-x64 --self-contained false -o build/rpm-ui
#   tar -C build -czf build/rpmbuild/SOURCES/mc264-ui.tar.gz rpm-ui   # 顶层目录改名 mc264-ui
#   cp build/mc264-core packaging/mc264.desktop packaging/mc264.svg \
#      packaging/mc264.metainfo.xml LICENSE build/rpmbuild/SOURCES/
#   rpmbuild -bb packaging/mc264.spec --define "_topdir $PWD/build/rpmbuild" \
#            --define "mc264_version 26.3" --define "payload_arch $(uname -m)"
#
# 安装后：/usr/bin/mc264（入口）→ /usr/lib64/mc264/（界面）+ /usr/libexec/mc264/mc264-core。
# 配置与游戏目录不进系统路径：核心发现自己不可写（/usr/libexec）就落到 ~/.local/share/mc264/。

%{!?mc264_version: %global mc264_version 26.3}
%{!?mc264_release: %global mc264_release 1}
%{!?payload_arch: %global payload_arch x86_64}
%{!?mc264_self_contained: %global mc264_self_contained 0}
# 不生成 -debuginfo 子包：省掉 debugedit / eu-strip 依赖
%global debug_package %{nil}
%global __strip /bin/true

Name:           mc264
Version:        %{mc264_version}
Release:        %{mc264_release}%{?dist}
Summary:        Minecraft 26.3 launcher (C# / Avalonia, Wayland-ready)
License:        AGPL-3.0-or-later
URL:            https://github.com/zzxwithbus19/one-263-linux
BuildArch:      %{payload_arch}

Source0:        mc264-ui.tar.gz
Source1:        mc264-core
Source2:        mc264.desktop
Source3:        mc264.svg
Source4:        LICENSE
Source5:        mc264.metainfo.xml

# 核心用系统 curl 下载（不链 libcurl）；界面是 .NET，框架依赖包需要 .NET 11 运行时
Requires:       curl
Requires:       xdg-utils
Requires:       fontconfig
%if "%{mc264_self_contained}" == "0"
Requires:       dotnet-runtime-11.0
%endif

%description
Minecraft 26.3 的 Linux 原生启动器。界面用 C# + Avalonia 12 手写（不套 Electron、
不嵌浏览器），下载 / 校验 / 启动参数 / Modrinth 由同仓库的 C++26 核心负责，
两者通过 JSON 行协议通信。

功能：在线下载游戏（Mojang 官方 CDN 或 bmclapi 镜像，SHA1 校验 + 本地缓存）、
Java 探测与版本闸门、兼容性查验、内存图形化配置、版本隔离、Fabric / Quilt /
NeoForge 加载器安装、Modrinth 资源搜索与安装、崩溃日志摘要。

本包不包含任何 Mojang 游戏文件或 Java 运行时，首次使用请在「下载游戏」页获取。

%prep
%setup -q -n mc264-ui

%build
# 预编译二进制，无编译步骤

%install
rm -rf %{buildroot}
# 界面：publish 输出整目录搬进 %{_libdir}/mc264
install -d %{buildroot}%{_libdir}/mc264
cp -a . %{buildroot}%{_libdir}/mc264/
# 核心：可执行文件放 libexec（界面通过 MC264_CORE 找它）
install -D -m 0755 %{SOURCE1} %{buildroot}%{_libexecdir}/mc264/mc264-core
# 入口：绝对路径直接指向 RPM 布局（解包测试时仍可用 MC264_CORE 覆盖）
install -d %{buildroot}%{_bindir}
cat > %{buildroot}%{_bindir}/mc264 <<EOF
#!/bin/sh
# mc264 启动器入口。界面在 %{_libdir}/mc264，核心在 %{_libexecdir}/mc264；
# 两个路径在打包时写入（按架构 libdir 可能是 /usr/lib 或 /usr/lib64），别再手改。
MC264_CORE="\${MC264_CORE:-%{_libexecdir}/mc264/mc264-core}"
export MC264_CORE
exec %{_libdir}/mc264/mc264 "\$@"
EOF
chmod 0755 %{buildroot}%{_bindir}/mc264
install -D -m 0644 %{SOURCE2} %{buildroot}%{_datadir}/applications/mc264.desktop
install -D -m 0644 %{SOURCE3} %{buildroot}%{_datadir}/icons/hicolor/scalable/apps/mc264.svg
install -D -m 0644 %{SOURCE5} %{buildroot}%{_datadir}/metainfo/mc264.metainfo.xml
install -D -m 0644 %{SOURCE4} %{buildroot}%{_datadir}/licenses/%{name}/LICENSE

%files
%{_bindir}/mc264
%{_libdir}/mc264/
%{_libexecdir}/mc264/
%{_datadir}/applications/mc264.desktop
%{_datadir}/icons/hicolor/scalable/apps/mc264.svg
%{_datadir}/metainfo/mc264.metainfo.xml
%license %{_datadir}/licenses/%{name}/LICENSE

%changelog
* Fri Dec 04 2026 mc264 <noreply@example.com> - 26.3-1
- C# / Avalonia UI + C++26 core (JSON line protocol), prebuilt binary package
