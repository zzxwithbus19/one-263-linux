// safe_path.hpp -- 输出路径守卫（C++26，header-only）
//
// 规则（默认，无需配置）：
//   1. 所有写入目标必须位于「沙箱根目录」之下。默认沙箱根 = mc264-linux 项目目录
//      （自动从可执行文件位置/当前目录向上找 Makefile + src/mc264_core.cpp 推导）。
//   2. 沙箱外的系统敏感路径一律硬拒绝：/、/etc、/usr、/bin、/sbin、/lib*、
//      /boot、/dev、/proc、/sys、/root、/var、/opt、/run、/srv、/mnt、/media、
//      /home（含其子目录，避免把文件散落到用户主目录）。
//   3. 沙箱外的其它路径（如 /tmp、/data）默认也拒绝，除非 MC264_ALLOW_OUTSIDE=1。
//   4. 路径先 weakly_canonical 规范化，能挡住 ".." 穿越与符号链接逃逸。
//
// 环境变量：
//   MC264_SANDBOX_ROOT   覆盖沙箱根目录（例如放到专用数据盘）
//   MC264_ALLOW_OUTSIDE=1 允许沙箱外、非系统敏感路径（需谨慎）
//
// 注意：只校验「写入」目标；只读来源（已有 .minecraft、Java runtime、launcher ELF）
// 不受限制，方便复用官方启动器已下载的文件。
#pragma once

#include "fs_util.hpp"
#include "result.hpp"

#include <algorithm>
#include <cctype>
#include <cwctype>
#include <filesystem>
#include <string>
#include <vector>

namespace mc264::safe {

namespace fs = std::filesystem;

inline fs::path normalize(const fs::path& p) {
    std::error_code ec;
    fs::path abs = fs::absolute(p, ec);
    if (ec) return p.lexically_normal();
    fs::path can = fs::weakly_canonical(abs, ec);
    if (ec) return abs.lexically_normal();
    return can.lexically_normal();
}

inline bool sameComponent(const fs::path& a, const fs::path& b) {
#ifdef _WIN32
    const std::wstring x = a.native(), y = b.native();
    return x.size() == y.size() && std::equal(x.begin(), x.end(), y.begin(), [](wchar_t c, wchar_t d) {
        return std::towlower(c) == std::towlower(d);
    });
#else
    return a == b;
#endif
}

// p == root 或 p 在 root 之下；Windows NTFS 路径比较不区分大小写。
inline bool isUnder(const fs::path& p, const fs::path& root) {
    auto pit = p.begin(), rend = root.end();
    for (auto rit = root.begin(); rit != rend; ++rit, ++pit) {
        if (pit == p.end() || !sameComponent(*pit, *rit)) return false;
    }
    return true;
}

// 系统关键路径：不允许作为沙箱根，也不允许写入（沙箱内例外见 checkWrite）
// 注意：这里同时收「字面路径」和「解析符号链接后的真实路径」。
// macOS 的 /etc -> private/etc、/tmp -> private/tmp 这类系统链接很常见，
// 而写入目标都过了 weakly_canonical，只收字面路径会让黑名单被静默绕过。
inline const std::vector<fs::path>& critical() {
    static const std::vector<fs::path> v = [] {
        std::vector<fs::path> out;
#ifdef _WIN32
        for (const char* key : {"SystemRoot", "ProgramFiles", "ProgramFiles(x86)", "ProgramData"}) {
            const std::string value = mc264::fsx::env(key);
            if (!value.empty()) out.push_back(mc264::fsx::fromUtf8(value));
        }
        if (out.empty()) out.emplace_back("C:\\Windows");
#else
        for (const char* p : {"/etc", "/usr", "/bin", "/sbin", "/lib", "/lib64", "/lib32",
                              "/libx32", "/boot", "/dev", "/proc", "/sys", "/root", "/var",
                              "/opt", "/run", "/srv", "/mnt", "/media", "/selinux"}) {
            const fs::path raw(p);
            out.push_back(raw);
            std::error_code ec;
            const fs::path real = fs::weakly_canonical(raw, ec);
            if (!ec && real != raw) out.push_back(real);
        }
#endif
        return out;
    }();
    return v;
}
inline bool isCritical(const fs::path& abs) {
#ifdef _WIN32
    if (abs == abs.root_path()) return true;
#else
    if (abs == fs::path("/")) return true;
#endif
    for (const auto& b : critical()) if (isUnder(abs, b)) return true;
    return false;
}
inline bool isBlocked(const fs::path& abs) {
#ifdef _WIN32
    return isCritical(abs);
#else
    return isCritical(abs) || isUnder(abs, fs::path("/home"));
#endif
}

inline fs::path defaultSandboxRoot(const char* argv0 = nullptr) {
    std::string env = mc264::fsx::env("MC264_SANDBOX_ROOT");
    if (!env.empty()) return normalize(mc264::fsx::fromUtf8(env));
    // 锚点必须是仓库里真实存在的文件：旧版探测 src/build_263.cpp（早已改名/不存在），
    // 导致“向上找项目根”永远失败、静默退化成 current_path()。
    auto probe = [](fs::path p) -> fs::path {
        for (int i = 0; i < 5 && !p.empty(); ++i, p = p.parent_path()) {
            if (mc264::fsx::isFile(p / "Makefile") &&
                (mc264::fsx::isFile(p / "src/mc264_core.cpp") ||
                 mc264::fsx::isFile(p / "include/launcher_core.hpp")))
                return p;
        }
        return {};
    };
    if (argv0) {
        fs::path r = probe(fs::absolute(mc264::fsx::fromUtf8(argv0)).parent_path());
        if (!r.empty()) return normalize(r);
    }
    fs::path r = probe(fs::current_path());
    if (!r.empty()) return normalize(r);
    return normalize(fs::current_path());
}

struct Policy {
    fs::path sandboxRoot;
    bool allowOutside = false;
    // 用户显式指定的目录（比如自己选在 ~/Games 下的游戏目录）：也算可信写入区。
    // 系统关键路径（/etc、/usr…）不会被加进来，见 Layout::at()。
    std::vector<fs::path> extraRoots;
};

inline Policy policyFromEnv(const char* argv0 = nullptr) {
    Policy p;
    p.sandboxRoot = defaultSandboxRoot(argv0);
    p.allowOutside = mc264::fsx::env("MC264_ALLOW_OUTSIDE") == "1";
    return p;
}

// 校验写入目标：成功返回规范化后的绝对路径，失败返回面向用户的原因。
// （旧结构体 safe::Result 与 mc264::Result 重名，已删除。）
[[nodiscard]] inline mc264::Result<fs::path> checkWrite(const fs::path& target, const Policy& pol) {
    fs::path abs = normalize(target);
    fs::path root = normalize(pol.sandboxRoot);
    if (isCritical(root))
        return mc264::fail("沙箱根目录本身是系统敏感路径: " + mc264::fsx::toUtf8(root));
    if (isUnder(abs, root)) return abs;
    for (const auto& extra : pol.extraRoots)
        if (isUnder(abs, normalize(extra))) return abs;
    if (isBlocked(abs))
        return mc264::fail("拒绝写入受保护目录: " + mc264::fsx::toUtf8(abs) +
                           "（系统目录和盘符根目录一律禁用）");
    if (!pol.allowOutside)
        return mc264::fail("输出超出沙箱根目录 " + mc264::fsx::toUtf8(root) +
                           "；可设置 MC264_SANDBOX_ROOT 或 MC264_ALLOW_OUTSIDE=1");
    return abs;
}

inline std::string describe(const Policy& p) {
    return "沙箱根=" + mc264::fsx::toUtf8(normalize(p.sandboxRoot)) +
           (p.allowOutside ? " | 允许沙箱外非敏感路径" : " | 仅限沙箱内");
}

} // namespace mc264::safe
