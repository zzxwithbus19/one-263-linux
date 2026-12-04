#!/usr/bin/env bash
# 把启动器打成 rpm：C#（Avalonia）界面 + C++26 核心。
#   bash packaging/build-rpm.sh                     输出 dist/mc263-<ver>-1.<arch>.rpm
#   bash packaging/build-rpm.sh --self-contained    把 .NET 运行时打进包里（不依赖 dotnet-runtime-11.0）
#   bash packaging/build-rpm.sh --out ~/rpms --release 2
#
# 框架依赖包（默认）约 25 MB，需要系统有 dotnet-runtime-11.0（Fedora 45 仓库自带）；
# 自包含包约 100 MB，Fedora 44 这类没有 .NET 11 的系统也能装。
#
# 只写项目内的 build/ 与 dist/，不碰系统路径；不需要 root。
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
VERSION="26.3"
RELEASE="1"
OUT="$ROOT/dist"
TOP="$ROOT/build/rpmbuild"
ARCH="$(uname -m)"
RID=""
SELF_CONTAINED=0
SIGN_KEY=""
SKIP_SMOKE=0

usage() {
    cat <<'EOF'
用法: build-rpm.sh [--out DIR] [--version VER] [--release N] [--arch ARCH] [--topdir DIR]
                   [--self-contained] [--rid RID] [--sign KEYID] [--skip-smoke]

  --out DIR         rpm 输出目录（默认 dist/）
  --version VER     包版本号（默认 26.3）
  --release N       包 release 号（默认 1；同版本改了内容要 +1，否则 dnf 视为已装）
  --arch ARCH       包架构（默认 uname -m）
  --topdir DIR      rpmbuild 工作目录（默认 build/rpmbuild）
  --self-contained  把 .NET 运行时一起打进去（默认只依赖 dotnet-runtime-11.0）
  --rid RID         .NET RuntimeIdentifier（默认按 --arch 推：x86_64→linux-x64）
  --sign KEYID      用 GPG 密钥给 rpm 签名
  --skip-smoke      不打完立刻解包跑一次首屏渲染

依赖: rpm-build、.NET 11 SDK、g++（编核心）、cpio/rpm2cpio（冒烟用）
EOF
}

die() { echo "错误: $*" >&2; exit 1; }

while [[ $# -gt 0 ]]; do
    case "$1" in
        --out) OUT="$2"; shift 2;;
        --version) VERSION="$2"; shift 2;;
        --release) RELEASE="$2"; shift 2;;
        --arch) ARCH="$2"; shift 2;;
        --topdir) TOP="$2"; shift 2;;
        --self-contained) SELF_CONTAINED=1; shift;;
        --rid) RID="$2"; shift 2;;
        --sign) SIGN_KEY="$2"; shift 2;;
        --skip-smoke) SKIP_SMOKE=1; shift;;
        -h|--help) usage; exit 0;;
        *) usage >&2; die "未知参数: $1";;
    esac
done

command -v rpmbuild >/dev/null 2>&1 || die "缺 rpmbuild（Fedora: sudo dnf install rpm-build；openSUSE: sudo zypper install rpm-build）"
command -v dotnet >/dev/null 2>&1 || die "缺 dotnet（Fedora: sudo dnf install dotnet-sdk-11.0）"

if [[ -z "$RID" ]]; then
    case "$ARCH" in
        x86_64) RID="linux-x64";;
        aarch64) RID="linux-arm64";;
        *) die "不认识 $ARCH；用 --rid 指定 .NET RID（如 linux-x64 / linux-arm64）";;
    esac
fi

echo "==> 编译 C++ 核心 build/mc263-core（装包的人不需要编译器）"
make -s -C "$ROOT" build/mc263-core
[[ -x "$ROOT/build/mc263-core" ]] || die "build/mc263-core 不存在"

echo "==> 发布界面（$RID，$([[ $SELF_CONTAINED == 1 ]] && echo 自包含 || echo 框架依赖)）"
UI_STAGE="$ROOT/build/rpm-ui"
rm -rf "$UI_STAGE"
SC_FLAG="false"
[[ $SELF_CONTAINED == 1 ]] && SC_FLAG="true"
dotnet publish "$ROOT/ui/mc263.csproj" -c Release -r "$RID" --self-contained "$SC_FLAG" \
    -p:DebugType=None -p:DebugSymbols=false -o "$UI_STAGE" --nologo -v q
[[ -f "$UI_STAGE/mc263.dll" ]] || die "dotnet publish 没有产出 mc263.dll"
UI_SIZE="$(du -sh "$UI_STAGE" | cut -f1)"

echo "==> 准备 SOURCES（界面 $UI_SIZE）"
rm -rf "$TOP"
mkdir -p "$TOP"/{SOURCES,SPECS,BUILD,RPMS,SRPMS}
# 顶层目录名固定为 mc263-ui：spec 里用 %setup -n mc263-ui
rm -rf "$ROOT/build/mc263-ui"
cp -a "$UI_STAGE" "$ROOT/build/mc263-ui"
tar -C "$ROOT/build" -czf "$TOP/SOURCES/mc263-ui.tar.gz" mc263-ui
rm -rf "$ROOT/build/mc263-ui" "$UI_STAGE"
cp "$ROOT/build/mc263-core"          "$TOP/SOURCES/mc263-core"
cp "$ROOT/packaging/mc263.desktop"   "$TOP/SOURCES/mc263.desktop"
cp "$ROOT/packaging/mc263.svg"       "$TOP/SOURCES/mc263.svg"
cp "$ROOT/packaging/mc263.metainfo.xml" "$TOP/SOURCES/mc263.metainfo.xml"
cp "$ROOT/LICENSE"                   "$TOP/SOURCES/LICENSE"

echo "==> rpmbuild"
SIGN_DEFS=()
if [[ -n "$SIGN_KEY" ]]; then
    command -v gpg >/dev/null 2>&1 || die "签名需要 gpg（Fedora: sudo dnf install gnupg2）"
    SIGN_DEFS=(--define "_openpgp_sign gpg" --define "_openpgp_autosign_id $SIGN_KEY")
fi

rpmbuild -bb "$ROOT/packaging/mc263.spec" \
    --define "_topdir $TOP" \
    --define "mc263_version $VERSION" \
    --define "mc263_release $RELEASE" \
    --define "payload_arch $ARCH" \
    --define "mc263_self_contained $SELF_CONTAINED" \
    "${SIGN_DEFS[@]}"

mkdir -p "$OUT"
find "$TOP/RPMS" -name '*.rpm' -exec cp -v {} "$OUT"/ \;

# 额外产出一份不带发行版后缀的别名，方便 install.sh 用固定 URL 下载
STABLE="$OUT/mc263-$VERSION-$RELEASE.$ARCH.rpm"
SRC_RPM="$(find "$TOP/RPMS" -name "mc263-$VERSION-$RELEASE.*.rpm" | head -1)"
[[ -n "$SRC_RPM" ]] && cp -f "$SRC_RPM" "$STABLE"

echo "==> 包内清单"
rpm -qpl "$STABLE" | sed 's/^/  /'
echo "==> 运行时依赖"
rpm -qpR "$STABLE" | grep -E '^(dotnet|curl|xdg|fontconfig|libQt|libGL)' | sed 's/^/  /' || true

# 冒烟：解包到 build/rpm-smoke，用包里的二进制离屏渲染首屏
if [[ $SKIP_SMOKE == 0 ]]; then
    echo "==> 冒烟（解包后跑一次 --export）"
    STAGE="$ROOT/build/rpm-smoke"
    rm -rf "$STAGE"
    mkdir -p "$STAGE"
    rpm2cpio "$STABLE" | (cd "$STAGE" && cpio -idm --quiet)
    LIBDIR="$(dirname "$(find "$STAGE" -name mc263.dll -printf '%p\n' | head -1)")"
    [[ -n "$LIBDIR" ]] || die "包内找不到 mc263.dll"
    CORE="$(find "$STAGE" -path '*/libexec/mc263/mc263-core' | head -1)"
    [[ -n "$CORE" ]] || die "包内找不到 mc263-core"
    sh -n "$STAGE/usr/bin/mc263" || die "入口脚本语法错误"
    MC263_CORE="$CORE" timeout 180 "$LIBDIR/mc263" --export "$STAGE/smoke.png" >/dev/null
    [[ -s "$STAGE/smoke.png" ]] || die "冒烟失败：没有生成截图"
    echo "  截图: $STAGE/smoke.png（$(du -h "$STAGE/smoke.png" | cut -f1)）"
fi

if [[ -n "$SIGN_KEY" ]]; then
    echo "==> 校验签名"
    rpm -qp --qf '  %{NAME}: %{SIGPGP:pgpsig}\n' "$STABLE"
    gpg --armor --export "$SIGN_KEY" > "$OUT/mc263-signing-key.asc"
    echo "  公钥已导出: $OUT/mc263-signing-key.asc"
    echo "  用户侧: sudo rpmkeys --import mc263-signing-key.asc 之后 dnf install 直接通过"
fi

echo "==> 生成 SHA256SUMS（离线兜底；GitHub 会给每个 asset 自动附 sha256 digest）"
CHECK_FILES=("$OUT"/mc263-*.rpm)
[[ -f "$OUT/mc263-signing-key.asc" ]] && CHECK_FILES+=("$OUT/mc263-signing-key.asc")
( cd "$OUT" && sha256sum "${CHECK_FILES[@]##*/}" > SHA256SUMS )

echo "==> 产物"
ls -lh "$OUT"/*.rpm
echo
echo "本机安装: sudo dnf install $STABLE      # 或 sudo zypper install $STABLE"
echo "          装完直接运行 mc263（或从应用菜单启动）"
echo "校验完整性: cd $OUT && sha256sum -c SHA256SUMS"
echo "发布到 Releases: rpm + SHA256SUMS（+ 可选公钥）。"
[[ $SELF_CONTAINED == 0 ]] && echo "注意: 框架依赖包需要 dotnet-runtime-11.0；Fedora 44 或没有 .NET 11 的系统用 --self-contained 重打。"
