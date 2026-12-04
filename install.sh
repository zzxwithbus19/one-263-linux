#!/usr/bin/env bash
# mc263 一键安装
#   运行基线：Qt ≥ 6.11（Debian 14 / Fedora 45 的 6.11.2、Arch 的 6.12）；
#   源码构建基线是 C++26 + GCC 16，安装二进制包时不需要编译器。
#   按发行版分流（不是按"装了哪个包管理器"）：
#     Arch 系   → pacman 装 .pkg.tar.zst
#     Debian 系 → apt 装 .deb（Debian 14+）
#     Fedora 系 → 不装，打印 COPR 的 dnf 命令后退出（Fedora 44/45，COPR 用 Fedora 密钥签名）
#     SUSE 系   → 不装，打印 COPR 的 zypper addrepo 命令后退出（同一个项目有 Tumbleweed chroot）
#     其它      → 独立 ELF
#   --elf / --rpm / --pacman / --deb / --uninstall / --tag <tag> 可强制指定路线
#   脚本用 bash 写（Arch / Debian / Fedora 都自带 bash），zsh 也能直接跑。
#   先下载再执行，别用 `curl … | sh`：Kali 等的 /bin/sh 是 dash，语法直接炸。
#
#   curl -fsSLO https://raw.githubusercontent.com/zzxwithbus19/one-263-linux/main/install.sh
#   bash ./install.sh                        # 或者 zsh ./install.sh
#   bash ./install.sh --tag pre非生产         # 装某个 pre-release
#
# 环境变量：MC263_VER、MC263_PKGREL、MC263_DEB_REV、MC263_BIN_DIR、MC263_KEEP_DIR、MC263_REPO、MC263_TAG

# ---------- shell 守卫 ----------
# 这里只用 POSIX 语法，dash 也读得懂：万一有人还是 `curl … | sh`（Kali 的 /bin/sh
# 就是 dash），先给能照抄的命令再退出，别让人对着一堆语法报错猜。
if [ -z "${BASH_VERSION:-}" ] && [ -z "${ZSH_VERSION:-}" ]; then
    cat >&2 <<'EOF'
错误: 本脚本用 bash 写，请这样跑：
  curl -fsSLO https://raw.githubusercontent.com/zzxwithbus19/one-263-linux/main/install.sh
  bash ./install.sh          # 或者 zsh ./install.sh
EOF
    exit 1
fi

# 目标 shell 是 bash（三个发行版都默认有）。脚本只用 bash 与 zsh 的共通写法：
# 不用数组 / mapfile / ${var,,} 这类 zsh 没有的东西，所以 zsh ./install.sh 也能跑。
set -euo pipefail

REPO="${MC263_REPO:-zzxwithbus19/one-263-linux}"
VER="${MC263_VER:-26.3}"
PKGREL="${MC263_PKGREL:-14}"   # 与 packaging/PKGBUILD 的 pkgrel 保持一致
DEBREV="${MC263_DEB_REV:-1}"   # 与 packaging/build-deb.sh 的修订号保持一致
TAG="${MC263_TAG:-}"
ARCH="$(uname -m)"
# dpkg 的架构名和 uname 不一样：x86_64 → amd64，aarch64 → arm64
case "$ARCH" in
    x86_64)  DEB_ARCH=amd64 ;;
    aarch64) DEB_ARCH=arm64 ;;
    *)       DEB_ARCH="$ARCH" ;;
esac
API="https://api.github.com/repos/$REPO"
BASE="https://github.com/$REPO/releases/latest/download"

step() { printf '\033[1m==> %s\033[0m\n' "$*"; }
warn() { printf '注意: %s\n' "$*" >&2; }
die()  { printf '错误: %s\n' "$*" >&2; exit 1; }

if [ "$(id -u)" -eq 0 ]; then SUDO=""; DEFAULT_BIN="/usr/local/bin"; else SUDO="sudo"; DEFAULT_BIN="$HOME/.local/bin"; fi
BIN_DIR="${MC263_BIN_DIR:-$DEFAULT_BIN}"

# 帮助内嵌在脚本里：管道执行（curl | bash，脚本体就是标准输入）时 $0 不是本文件，
# 以前用 sed 从 $0 里截注释，管道下只会读到 shell 的二进制。
usage() {
    cat <<'EOF'
mc263 一键安装
  运行基线：Qt >= 6.11（Debian 14 / Fedora 45 的 6.11.2、Arch 的 6.12）
  构建基线：C++26 + GCC 16（装二进制包不需要编译器）

发行版分流（不是按"装了哪个包管理器"）：
  Arch 系   → pacman 装 .pkg.tar.zst
  Debian 系 → apt 装 .deb（Debian 14+）
  Fedora 系 → 不装，打印 COPR 的 dnf 命令后退出（Fedora 44/45）
  SUSE 系   → 不装，打印 COPR 的 zypper addrepo 命令后退出
  其它      → 独立 ELF

选项：
  --elf            强制走独立 ELF（不经过包管理器）
  --rpm            强制走 rpm（dnf / zypper）
  --pacman         强制走 pacman 本地包
  --deb            强制走 .deb
  --tag <tag>      指定 release tag（可装 pre-release）
  -u, --uninstall  卸载（保留 ~/.local/share/mc263）
  -h, --help       显示本帮助

用法（bash / zsh 都行；先下载再执行，不需要 chmod +x）：
  curl -fsSLO https://raw.githubusercontent.com/zzxwithbus19/one-263-linux/main/install.sh
  bash ./install.sh              # 或者 zsh ./install.sh
  bash ./install.sh --elf        # 换路线 / 指定 tag 同理
  bash ./install.sh --tag pre非生产

环境变量：MC263_VER、MC263_PKGREL、MC263_DEB_REV、MC263_BIN_DIR、MC263_KEEP_DIR、MC263_REPO、MC263_TAG
EOF
}

# ---------- Qt 运行时版本闸门 ----------
# 代码基线是 Qt >= 6.11（Debian 14 / Fedora 45 的 6.11.2、Arch 的 6.12）。
# libQt6Core.so.6 的 soname 不带次版本号，真实版本只能从符号链接目标里读；
# 装完提醒一句，比让用户对着「符号未定义」的启动失败自己猜要省事。
QT_MIN=6.11

qt_runtime_version() {
    lib="$(ldconfig -p 2>/dev/null | awk '/libQt6Core\.so\.6 /{print $NF; exit}')" || return 1
    [ -n "$lib" ] || return 1
    real="$(readlink -f "$lib" 2>/dev/null)" || return 1
    [ -n "$real" ] || return 1
    case "${real##*/}" in
        libQt6Core.so.*) ver="${real##*/libQt6Core.so.}" ;;
        *) return 1 ;;
    esac
    # 只认带次版本号的实体文件（libQt6Core.so.6.11.2）；只剩 .so.6 时报不出真实版本
    case "$ver" in *.*) ;; *) return 1 ;; esac
    case "$ver" in ''|*[!0-9.]*) return 1 ;; esac
    printf '%s\n' "$ver"
}

ver_ge() {  # ver_ge <已有版本> <要求版本>：按 . 分段比数字，相等算满足
    awk -v a="$1" -v b="$2" 'BEGIN {
        na = split(a, A, "."); nb = split(b, B, ".")
        n = (na > nb) ? na : nb
        for (i = 1; i <= n; i++) {
            x = (i <= na) ? A[i] + 0 : 0
            y = (i <= nb) ? B[i] + 0 : 0
            if (x > y) exit 0
            if (x < y) exit 1
        }
        exit 0
    }'
}

# 新的 rpm 包是「C# 界面 + C++ 核心」：不再需要 Qt，框架依赖形态需要 .NET 11 运行时。
# 包自己写了 Requires: dotnet-runtime-11.0，dnf/zypper 会补；这里只做兜底提示。
check_dotnet_runtime() {
    command -v dotnet >/dev/null 2>&1 || return 0
    if ! dotnet --list-runtimes 2>/dev/null | grep -q '^Microsoft.NETCore.App 11\.'; then
        warn "系统里没看到 .NET 11 运行时（Microsoft.NETCore.App 11.x）。"
        warn "框架依赖包需要它；如果这个包是用 --self-contained 打的就无所谓。"
    fi
}

check_qt_runtime() {
    qt_ver="$(qt_runtime_version)" || return 0     # 系统还没 Qt：依赖由包管理器补，别误报
    ver_ge "$qt_ver" "$QT_MIN" && return 0
    warn "系统 Qt 是 $qt_ver，低于本包基线 $QT_MIN（Debian 14+ / Fedora 45 / Arch 现行版本）"
    warn "mc263-qt 会因为缺符号启动失败；请先把系统升级到带 Qt >= $QT_MIN 的发行版"
}

# ---------- 发行版识别 ----------
# 不能只看 uname：Fedora 上可以装 CachyOS 内核（uname -r 里带 cachyos），系统仍是
# Fedora；Arch 上也能装 dnf，Fedora 上也能装 pacman。所以优先 /etc/os-release，
# uname 只在没有 os-release 时兜底（而且只用来区分大类，不用来判断具体发行版）。
os_release_file="${MC263_OS_RELEASE:-/etc/os-release}"
distro_ids() (
    if [ -r "$os_release_file" ]; then
        # shellcheck disable=SC1090
        . "$os_release_file" 2>/dev/null || true
        printf '%s %s\n' "${ID:-}" "${ID_LIKE:-}"
    else
        uname -s 2>/dev/null || true
    fi
)
DISTRO_IDS="$(distro_ids | tr '[:upper:]' '[:lower:]')"
case "$DISTRO_IDS" in
    *arch*|*manjaro*|*endeavouros*|*garuda*) DISTRO_FAMILY=arch ;;
    *debian*|*ubuntu*|*linuxmint*|*pop*|*elementary*|*kali*|*raspbian*|*zorin*|*neon*|*deepin*|*mx*)
                                              DISTRO_FAMILY=debian ;;
    *fedora*|*rhel*|*centos*|*rocky*|*alma*)  DISTRO_FAMILY=fedora ;;
    *suse*)                                   DISTRO_FAMILY=suse ;;
    *)                                        DISTRO_FAMILY=other ;;
esac

if command -v dnf >/dev/null 2>&1; then PM=dnf
elif command -v zypper >/dev/null 2>&1; then PM=zypper
elif command -v pacman >/dev/null 2>&1; then PM=pacman
elif command -v apt-get >/dev/null 2>&1; then PM=apt
else PM=""; fi

MODE="auto"
while [ $# -gt 0 ]; do
    case "$1" in
        --elf) MODE=elf ;;
        --rpm) MODE=rpm ;;
        --pacman) MODE=pacman ;;
        --deb) MODE=deb ;;
        -u|--uninstall) MODE=uninstall ;;
        --tag) TAG="${2:-}"; shift ;;
        -h|--help) usage; exit 0 ;;
        *) die "未知参数: $1（可用 --elf / --rpm / --pacman / --deb / --tag <tag> / --uninstall）" ;;
    esac
    shift
done

fetch() {  # fetch URL DEST
    if command -v curl >/dev/null 2>&1; then
        curl -fL --retry 3 --connect-timeout 15 -o "$2" "$1"
    elif command -v wget >/dev/null 2>&1; then
        wget -O "$2" "$1"
    else
        die "需要 curl 或 wget"
    fi
}

uninstall() {
    step "卸载 mc263"
    if command -v rpm >/dev/null 2>&1 && rpm -q mc263 >/dev/null 2>&1; then
        if [ "$PM" = dnf ]; then $SUDO dnf remove -y mc263; else $SUDO zypper --non-interactive remove mc263; fi
    fi
    if command -v pacman >/dev/null 2>&1 && pacman -Q mc263 >/dev/null 2>&1; then
        $SUDO pacman -R --noconfirm mc263
    fi
    if command -v dpkg >/dev/null 2>&1 && dpkg -s mc263 >/dev/null 2>&1; then
        # apt remove 会留下自动装的依赖，用户想清就 apt autoremove —— 脚本不替人删
        if command -v apt-get >/dev/null 2>&1; then
            $SUDO apt-get remove -y mc263
        else
            $SUDO dpkg -r mc263
        fi
    fi
    for p in "$HOME/.local/bin/mc263-qt" "/usr/local/bin/mc263-qt"; do
        [ -e "$p" ] && { $SUDO rm -f "$p"; echo "  已删除 $p"; }
    done
    echo "已卸载。用户数据（~/.local/share/mc263）保留，需要时手动删。"
}

# 装包要用 root：先把 sudo 凭证拿到手，别等下载完 20 MB 才在最后一步弹密码
# （管道执行时标准输入就是脚本体，中途再问密码容易卡住；所以先把凭证拿到手）
ask_for_root() {
    [ -n "$SUDO" ] || return 0            # 已经是 root
    step "需要管理员权限，先确认 sudo"
    if ! $SUDO -v; then
        die "拿不到 sudo 权限。可以改成用 root 跑：
  sudo bash ./install.sh --$MODE"
    fi
}

guide_copr() {
    case "$DISTRO_FAMILY" in
        suse)
            step "检测到 openSUSE 系（${DISTRO_IDS:-unknown}）"
            cat <<EOF

openSUSE 的包在同一个 COPR 项目里（opensuse-tumbleweed chroot）。
rpm 由 COPR 的密钥签名，但仓库元数据（repomd.xml）没有 .asc，所以先把公钥导入：

  sudo rpm --import https://download.copr.fedorainfracloud.org/results/cxc123/one-263-linux/pubkey.gpg
  sudo zypper addrepo https://download.copr.fedorainfracloud.org/results/cxc123/one-263-linux/opensuse-tumbleweed-x86_64/ one-263-linux
  sudo zypper refresh one-263-linux
  sudo zypper install mc263

这条路不需要本脚本，也不需要 --allow-unsigned-rpm。

只想拿一个二进制、不碰包管理器：

  bash ./install.sh --elf

非要装未签名的 rpm：

  bash ./install.sh --rpm
EOF
            ;;
        *)
            step "检测到 Fedora 系（${DISTRO_IDS:-unknown}）"
            cat <<EOF

Fedora 的包走 COPR 源，用 Fedora 官方密钥签名，dnf 会自动验签：

  sudo dnf copr enable cxc123/one-263-linux
  sudo dnf install mc263

这条路不需要本脚本，也不需要放宽任何校验。

只想拿一个二进制、不碰包管理器：

  bash ./install.sh --elf

非要用未签名的 rpm（Fedora 45+ 会拒装，见 README 6.4）：

  bash ./install.sh --rpm
EOF
            ;;
    esac
}

case "$ARCH" in
    x86_64|aarch64) ;;
    *) die "暂不支持架构 $ARCH（只有 x86_64 / aarch64）" ;;
esac

TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT INT TERM

if [ "$MODE" = uninstall ]; then uninstall; exit 0; fi
if [ "$MODE" = auto ]; then
    case "$DISTRO_FAMILY" in
        arch)
            command -v pacman >/dev/null 2>&1 || die "检测到 Arch 系（$DISTRO_IDS），但没找到 pacman"
            MODE=pacman
            ;;
        debian)
            command -v dpkg >/dev/null 2>&1 || die "检测到 Debian 系（$DISTRO_IDS），但没找到 dpkg"
            MODE=deb
            ;;
        fedora)
            # Fedora 45 起拒装未签名 rpm；COPR 那条线是官方密钥签名，直接导过去
            guide_copr
            exit 0
            ;;
        suse)
            guide_copr
            exit 0
            ;;
        *)
            if [ -n "$PM" ]; then MODE=rpm; else MODE=elf; fi
            ;;
    esac
fi

case "$MODE" in
    rpm|pacman|deb) ask_for_root ;;
esac

# ---------- 通过 GitHub API 找资产：支持 prerelease、任意资产名 ----------
RES_URL=""
RES_NAME=""
RES_DIGEST=""

resolve_via_api() {
    command -v python3 >/dev/null 2>&1 || return 1
    if [ -n "$TAG" ]; then
        enc="$(python3 -c 'import urllib.parse,sys;print(urllib.parse.quote(sys.argv[1],safe=""))' "$TAG")" || return 1
        endpoint="$API/releases/tags/$enc"
    else
        endpoint="$API/releases/latest"
    fi
    if ! fetch "$endpoint" "$TMP/rel.json" 2>/dev/null; then
        [ -n "$TAG" ] && return 1
        # 仓库只有 prerelease 时 /releases/latest 会 404，退回列表取最新一个
        fetch "$API/releases?per_page=1" "$TMP/rel.json" 2>/dev/null || return 1
    fi
    out="$(python3 - "$TMP/rel.json" "$MODE" "$VER" "$ARCH" "$PKGREL" "$DEBREV" "$DEB_ARCH" <<'PY'
import json, re, sys
path, mode, ver, arch, pkgrel, debrev, debarch = sys.argv[1:8]
try:
    data = json.load(open(path))
except Exception:
    sys.exit(1)
rel = data[0] if isinstance(data, list) else data
assets = rel.get("assets", [])

def pick():
    """按「同一版本里修订号最大」挑资产，不依赖写死的 pkgrel/deb rev。

    例：release 里有 mc263-26.3-10 和 mc263-26.3-11 两个 pacman 包时选 11；
    deb 同理选 26.3-2 而不是 26.3-1。这样 PKGBUILD 的 pkgrel 或 deb 的
    修订号涨了，install.sh 不用跟着改。
    """
    def name(a):
        return a.get("name", "")

    def by_rev(pattern):
        best = None
        for a in assets:
            m = re.match(pattern, name(a))
            if m:
                r = int(m.group("rev"))
                if best is None or r > best[0]:
                    best = (r, a)
        return best[1] if best else None

    if mode == "rpm":
        hit = by_rev(rf"^mc263-{re.escape(ver)}-(?P<rev>\d+)(?:\.[^.]+)*\.{re.escape(arch)}\.rpm$")
        if hit:
            return hit
        return next((a for a in assets
                     if name(a).startswith("mc263-") and name(a).endswith(".rpm")), None)
    if mode == "pacman":
        hit = by_rev(rf"^mc263-{re.escape(ver)}-(?P<rev>\d+)-{re.escape(arch)}\.pkg\.tar\.(?:zst|xz)$")
        if hit:
            return hit
        return next((a for a in assets
                     if name(a).startswith("mc263-") and name(a).endswith((".pkg.tar.zst", ".pkg.tar.xz"))), None)
    if mode == "deb":
        hit = by_rev(rf"^mc263_{re.escape(ver)}-(?P<rev>\d+)_{re.escape(debarch)}\.deb$")
        if hit:
            return hit
        return next((a for a in assets
                     if name(a).startswith("mc263_") and name(a).endswith(".deb")), None)
    exact = f"mc263-qt-{ver}-{arch}"
    hit = next((a for a in assets if a.get("name") == exact), None)
    if hit:
        return hit
    return next((a for a in assets
                 if name(a).startswith("mc263-qt")
                 and not name(a).endswith((".asc", ".sha256", ".txt"))), None)

a = pick()
if not a:
    sys.exit(1)
print(a.get("browser_download_url", ""))
print(a.get("name", ""))
print(a.get("digest") or "")
PY
)" || return 1
    RES_URL="$(printf '%s\n' "$out" | sed -n '1p')"
    RES_NAME="$(printf '%s\n' "$out" | sed -n '2p')"
    RES_DIGEST="$(printf '%s\n' "$out" | sed -n '3p')"
    [ -n "$RES_URL" ] && [ -n "$RES_NAME" ]
}

if resolve_via_api; then
    URL="$RES_URL"
    ASSET="$RES_NAME"
    [ -n "$TAG" ] && echo "  使用 tag: $TAG"
else
    if [ "$MODE" = rpm ]; then ASSET="mc263-$VER-1.$ARCH.rpm"
    elif [ "$MODE" = pacman ]; then ASSET="mc263-$VER-$PKGREL-$ARCH.pkg.tar.zst"
    elif [ "$MODE" = deb ]; then ASSET="mc263_${VER}-${DEBREV}_${DEB_ARCH}.deb"
    else ASSET="mc263-qt-$VER-$ARCH"; fi
    URL="$BASE/$ASSET"
    warn "拿不到 release 元数据（API 不可达或没有 python3），按固定文件名下载：$ASSET"
fi

step "下载 $ASSET"
if ! fetch "$URL" "$TMP/$ASSET"; then
    if [ "$MODE" = pacman ]; then
        die "下载失败：$URL
Arch 的 .pkg.tar.zst 由 main 分支的打包脚本产出，release 里不一定有。确认后重试，或先下载 install.sh 再走：
  bash ./install.sh"
    fi
    die "下载失败：$URL"
fi

# ---------- 校验：优先 GitHub digest，其次 SHA256SUMS ----------
step "校验下载完整性"
if [ -n "$RES_DIGEST" ]; then
    want="${RES_DIGEST#sha256:}"
    got="$(sha256sum "$TMP/$ASSET" | awk '{print $1}')"
    [ "$want" = "$got" ] || die "SHA256 不匹配（GitHub: $want，本地: $got）。文件可能损坏或被篡改"
    echo "  OK $ASSET（GitHub digest）"
elif fetch "$BASE/SHA256SUMS" "$TMP/SHA256SUMS" 2>/dev/null &&
     want="$(awk -v n="$ASSET" '$2 == n {print $1; exit}' "$TMP/SHA256SUMS")" && [ -n "$want" ]; then
    got="$(sha256sum "$TMP/$ASSET" | awk '{print $1}')"
    [ "$want" = "$got" ] || die "SHA256 不匹配（SHA256SUMS: $want，本地: $got）"
    echo "  OK $ASSET（SHA256SUMS）"
else
    warn "没拿到摘要，跳过校验"
fi

# ---------- 独立 ELF ----------
install_elf() {
    step "安装独立 ELF（不经过包管理器）"
    mkdir -p "$BIN_DIR"
    install -m 0755 "$TMP/$ASSET" "$BIN_DIR/mc263-qt"
    echo "  已安装到 $BIN_DIR/mc263-qt"

    if ! ldconfig -p 2>/dev/null | grep -q 'libQt6Widgets\.so\.6'; then
        warn "系统里没找到 libQt6Widgets.so.6，直接运行会失败。按发行版装（Qt 要 >= $QT_MIN）："
        echo "  Fedora:   sudo dnf install qt6-qtbase qt6-qtwayland curl" >&2
        echo "  openSUSE: sudo zypper install qt6-qtbase libQt6WaylandClient6 curl" >&2
        echo "  Arch:     sudo pacman -S qt6-base qt6-wayland curl" >&2
        echo "  Debian:   sudo apt install libqt6widgets6 libqt6dbus6 libqt6waylandclient6 curl" >&2
    fi
    check_qt_runtime
    command -v curl >/dev/null 2>&1 || warn "没有 curl，下载功能不可用（装一个即可）"

    case ":$PATH:" in
        *":$BIN_DIR:"*) ;;
        *) echo "提示：$BIN_DIR 不在 PATH 里，加一行：export PATH=\"$BIN_DIR:\$PATH\"" ;;
    esac
}

# ---------- deb ----------
# 顺序：apt-get install ./x.deb（自动补依赖）→ dpkg -i → apt-get -f install。
# 不 --force-depends、不预先 apt install 一堆依赖、不碰 /etc/apt：
# 最后一步 apt-get -f install 只会把「这个本地包声明的依赖」补齐，不会乱动别的包。
install_deb() {
    step "安装 mc263（apt 会从官方源补齐依赖）"
    deb="$1"
    if command -v apt-get >/dev/null 2>&1; then
        if $SUDO apt-get install -y "$deb"; then return 0; fi
        warn "apt-get install 失败，退回 dpkg -i + apt-get -f install（不强制装）"
    fi
    $SUDO dpkg -i "$deb" || true
    if command -v apt-get >/dev/null 2>&1; then
        $SUDO apt-get -f install -y || true
    fi
    if command -v dpkg >/dev/null 2>&1 && dpkg -s mc263 2>/dev/null | grep -q '^Status: install ok installed'; then
        return 0
    fi
    keep="$(keep_pkg "$(basename "$deb")")"
    printf '\n安装未完成：依赖没补齐或被系统策略挡住。\n\n' >&2
    printf '包已留在：%s\n\n' "$keep" >&2
    printf '手动排查：\n' >&2
    printf '  sudo apt install %s\n' "$keep" >&2
    printf '  sudo dpkg -i %s && sudo apt-get -f install\n\n' "$keep" >&2
    printf '本包基线是 Qt >= 6.11（Debian 14 起）。Debian 13 及更早只有 Qt 6.8，\n' >&2
    printf '装上也会因缺符号启动失败，支持范围是 Debian 14+；其它发行版请先确认\n' >&2
    printf 'Qt >= 6.11 再重跑本脚本（--elf 路线同样需要这个版本）：\n' >&2
    printf '  bash ./install.sh\n' >&2
    die "安装失败：$(basename "$deb")"
}

# ---------- rpm ----------
# 签名校验失败就失败：不自动跳过 GPG、不退化到 rpm --nosignature、不碰 /etc/rpm。
# 要不要冒这个险是用户自己的决定，脚本只负责把可复制的命令摆出来。
install_dnf() {
    step "安装 mc263（dnf 会校验签名）"
    $SUDO dnf install -y "$1"
}

sig_help() {  # sig_help <保留下来的包路径>
    keep="$1"
    printf '\n安装未完成：dnf / zypper 拒绝了这个包（签名或校验没通过）。\n\n' >&2
    printf 'Fedora 45 起 RPM 默认 %%_pkgverify_level all，未签名包会被直接拒绝，\n' >&2
    printf '这是系统的安全策略。本脚本不会替你绕过，也不会改动 /etc/rpm 的全局配置。\n\n' >&2
    printf '三条路，自己挑：\n\n' >&2
    printf '  1) 用已签名的 COPR 源（推荐，dnf 自动验签）\n' >&2
    printf '       sudo dnf copr enable cxc123/one-263-linux\n' >&2
    printf '       sudo dnf install mc263\n\n' >&2
    printf '  2) 不想走 rpm，就从源码跑（界面 + 核心都编）：\n' >&2
    printf '       git clone https://github.com/zzxwithbus19/one-263-linux && cd one-263-linux\n' >&2
    printf '       make && make run        # 或 make rpm 自己打一个包\n\n' >&2
    printf '  3) 你确认过来源、愿意自己承担风险，只对这一次放宽校验：\n' >&2
    printf '       sudo dnf install --nogpgcheck %s\n' "$keep" >&2
    printf '     这个包已留在上面这个路径。请不要为此修改 /etc/rpm/macros.verify。\n' >&2
}

keep_pkg() {  # keep_pkg <文件名>：失败时把包留在用户能找到的地方，临时目录会被清掉
    keep_dir="${MC263_KEEP_DIR:-$PWD}"
    [ -w "$keep_dir" ] || keep_dir="$HOME"
    if cp -f "$TMP/$1" "$keep_dir/$1" 2>/dev/null; then
        printf '%s/%s\n' "$keep_dir" "$1"
    else
        printf '%s\n' "$1"
    fi
}

if [ "$MODE" = elf ]; then
    install_elf
elif [ "$MODE" = pacman ]; then
    step "安装 mc263（pacman 本地包，依赖从官方源补）"
    if ! $SUDO pacman -U --noconfirm "$TMP/$ASSET"; then
        warn "pacman -U 失败。若是缺依赖，先自己装："
        echo "  sudo pacman -S --needed qt6-base qt6-wayland curl" >&2
        echo "然后重跑：bash ./install.sh --pacman" >&2
        die "安装失败：$ASSET"
    fi
    check_qt_runtime
elif [ "$MODE" = deb ]; then
    install_deb "$TMP/$ASSET"
    check_qt_runtime
else
    if fetch "$BASE/mc263-signing-key.asc" "$TMP/key.asc" 2>/dev/null; then
        step "导入签名公钥"
        $SUDO rpmkeys --import "$TMP/key.asc" 2>/dev/null ||
            warn "公钥导入失败：签名将无法验证，安装会被拒绝（脚本不会绕过）"
    fi

    if [ "$PM" = dnf ]; then
        step "安装 mc263（dnf 会自动拉 dotnet-runtime-11.0 / curl 等依赖）"
        if ! install_dnf "$TMP/$ASSET"; then
            sig_help "$(keep_pkg "$ASSET")"
            exit 1
        fi
    else
        step "安装 mc263（zypper 会自动拉运行依赖）"
        if ! $SUDO zypper --non-interactive install "$TMP/$ASSET"; then
            sig_help "$(keep_pkg "$ASSET")"
            exit 1
        fi
    fi
    check_dotnet_runtime
fi

step "完成"
case "$MODE" in
    elf|pacman|deb) echo "启动：mc263-qt    或应用菜单里的「Minecraft 26.3」" ;;
    *)              echo "启动：mc263       或应用菜单里的「Minecraft 26.3」" ;;
esac
echo "卸载：bash ./install.sh --uninstall（install.sh 删了就重新下载一次）"
