// fs_util.hpp -- 文件系统小工具（C++26 / POSIX，header-only）
//
// 失败一律走 mc263::Status / Result<T>（见 result.hpp），不再用 std::string& err 出参。
#pragma once

#include "result.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <ranges>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace mc263 {
namespace fsx {

namespace fs = std::filesystem;

inline std::string env(const std::string& key, const std::string& def = "") {
    const char* v = std::getenv(key.c_str());
    return (v && *v) ? std::string(v) : def;
}
inline std::string home() {
    std::string h = env("HOME");
    if (!h.empty()) return h;
    // 兜底：passwd
    const char* p = std::getenv("USER");
    return p ? std::string("/home/") + p : std::string("/tmp");
}

// 保留这两个名字供既有调用点使用（内部走 C++20 的 string 成员）
inline bool endsWith(std::string_view s, std::string_view suffix) {
    return s.ends_with(suffix);
}
inline bool contains(std::string_view s, std::string_view needle) {
    return s.contains(needle);
}
inline bool exists(const fs::path& p) { return fs::exists(p); }
inline bool isFile(const fs::path& p) { std::error_code ec; return fs::is_regular_file(p, ec); }
inline bool isDir(const fs::path& p) { std::error_code ec; return fs::is_directory(p, ec); }

inline uint64_t fileSize(const fs::path& p) {
    std::error_code ec;
    auto sz = fs::file_size(p, ec);
    return ec ? 0 : static_cast<uint64_t>(sz);
}
inline uint64_t dirSize(const fs::path& p) {
    uint64_t total = 0;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(p, fs::directory_options::skip_permission_denied, ec), end;
         !ec && it != end; it.increment(ec)) {
        if (it->is_regular_file(ec)) total += fileSize(it->path());
    }
    return total;
}
inline size_t countFiles(const fs::path& p, const std::string& ext = "") {
    size_t n = 0;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(p, fs::directory_options::skip_permission_denied, ec), end;
         !ec && it != end; it.increment(ec)) {
        if (it->is_regular_file(ec) && (ext.empty() || endsWith(it->path().filename().string(), ext))) ++n;
    }
    return n;
}

// 人类可读大小：输出格式必须与旧 snprintf("%.1f") 逐字一致（UI 与日志都用它）
inline std::string humanSize(uint64_t b) {
    if (b >= 1024ull * 1024 * 1024) return std::format("{:.1f} GB", b / 1073741824.0);
    if (b >= 1024ull * 1024) return std::format("{:.1f} MB", b / 1048576.0);
    if (b >= 1024) return std::format("{:.1f} KB", b / 1024.0);
    return std::format("{} B", b);
}

[[nodiscard]] inline Status makeDirs(const fs::path& p) {
    std::error_code ec;
    fs::create_directories(p, ec);
    if (ec) return fail("创建目录失败 " + p.string() + ": " + ec.message());
    return {};
}

[[nodiscard]] inline Status removeTree(const fs::path& p) {
    std::error_code ec;
    if (!fs::exists(p, ec)) return {};
    fs::remove_all(p, ec);
    if (ec) return fail("删除失败 " + p.string() + ": " + ec.message());
    return {};
}

inline uint32_t unixMode(const fs::path& p) {
    struct stat st{};
    if (::stat(p.c_str(), &st) != 0) return 0100644;
    uint32_t m = st.st_mode & 07777;
    return m ? m : 0100644;
}

[[nodiscard]] inline Status copyFile(const fs::path& src, const fs::path& dst, bool preserveMode = true) {
    std::error_code ec;
    fs::create_directories(dst.parent_path(), ec);
    if (!fs::copy_file(src, dst, fs::copy_options::overwrite_existing, ec) || ec)
        return fail("复制失败 " + src.string() + " -> " + dst.string() + ": " + ec.message());
    if (preserveMode) ::chmod(dst.c_str(), unixMode(src) & 0777);
    return {};
}

struct CopyStats { uint64_t files = 0, bytes = 0; };

// keep(relativePosixPath, isDir) -> true 表示保留；返回 false 且是目录时整棵子树跳过
[[nodiscard]] inline Status copyTree(const fs::path& src, const fs::path& dst,
                                     const std::function<bool(std::string_view, bool)>& keep,
                                     CopyStats& stats) {
    if (!isDir(src)) return fail("源目录不存在: " + src.string());
    if (auto r = makeDirs(dst); !r) return r;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(src, fs::directory_options::skip_permission_denied, ec), end;
         !ec && it != end; it.increment(ec)) {
        const fs::path& p = it->path();
        std::string rel = fs::relative(p, src, ec).generic_string();
        if (ec) return fail("计算相对路径失败: " + p.string());
        bool dir = it->is_directory(ec);
        if (!keep(rel, dir)) {
            if (dir) it.disable_recursion_pending();
            continue;
        }
        fs::path target = dst / fs::path(rel);
        if (dir) {
            if (auto r = makeDirs(target); !r) return r;
        } else {
            if (auto r = copyFile(p, target); !r) return r;
            ++stats.files;
            stats.bytes += fileSize(p);
        }
    }
    if (ec) return fail("遍历目录失败 " + src.string() + ": " + ec.message());
    return {};
}

// 非递归列出某目录下匹配扩展名的文件（排序后返回，保证 classpath 稳定）
inline std::vector<fs::path> listFiles(const fs::path& dir, const std::string& ext = "") {
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) return {};
    auto matched = std::views::filter([&ec, &ext](const fs::directory_entry& de) {
        return de.is_regular_file(ec) && (ext.empty() || endsWith(de.path().filename().string(), ext));
    });
    auto paths = std::views::transform([](const fs::directory_entry& de) { return de.path(); });
    auto out = fs::directory_iterator(dir, ec) | matched | paths | std::ranges::to<std::vector>();
    std::ranges::sort(out);
    return out;
}

// 递归列出匹配扩展名的文件
inline std::vector<fs::path> recursiveFiles(const fs::path& dir, const std::string& ext = "") {
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) return {};
    auto matched = std::views::filter([&ec, &ext](const fs::directory_entry& de) {
        return de.is_regular_file(ec) && (ext.empty() || endsWith(de.path().filename().string(), ext));
    });
    auto paths = std::views::transform([](const fs::directory_entry& de) { return de.path(); });
    auto out = fs::recursive_directory_iterator(dir, fs::directory_options::skip_permission_denied, ec)
             | matched | paths | std::ranges::to<std::vector>();
    std::ranges::sort(out);
    return out;
}

[[nodiscard]] inline Result<std::string> readText(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    if (!in) return fail("无法读取 " + p.string());
    std::string out;
    std::error_code ec;
    const auto sz = fs::file_size(p, ec);
    if (!ec) out.reserve(static_cast<std::size_t>(sz));
    out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    if (in.bad()) return fail("读取失败 " + p.string());
    return out;
}

[[nodiscard]] inline Status writeText(const fs::path& p, std::string_view text) {
    if (auto r = makeDirs(p.parent_path()); !r) return r;
    std::ofstream o(p, std::ios::binary | std::ios::trunc);
    if (!o) return fail("无法写入 " + p.string());
    o.write(text.data(), static_cast<std::streamsize>(text.size()));
    o.flush();
    if (!o) return fail("写文件失败 " + p.string());
    return {};
}

inline bool isWritableDir(const fs::path& p) {
    std::error_code ec;
    if (!fs::is_directory(p, ec)) return false;
    return ::access(p.c_str(), W_OK) == 0;
}

inline std::string relativePosix(const fs::path& root, const fs::path& p) {
    std::error_code ec;
    return fs::relative(p, root, ec).generic_string();
}

// 把 argv 拼成可读字符串（仅用于日志，不做 shell 转义）
inline std::string joinForLog(const std::vector<std::string>& v) {
    std::string out;
    for (const auto& s : v) {
        if (!out.empty()) out += ' ';
        bool needQuote = s.empty() || s.find_first_of(" \t\"'") != std::string::npos;
        if (!needQuote) out += s;
        else {
            out += '"';
            for (char c : s) { if (c == '"' || c == '\\') out += '\\'; out += c; }
            out += '"';
        }
    }
    return out;
}

} // namespace fsx
} // namespace mc263
