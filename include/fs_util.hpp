// fs_util.hpp -- 文件系统小工具（C++26，POSIX / Windows，header-only）
//
// 失败一律走 mc264::Status / Result<T>（见 result.hpp），不再用字符串出参传错误。
#pragma once

#include "result.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <ranges>
#include <string>
#include <string_view>
#include <sys/stat.h>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <io.h>
#include <process.h>
#else
#include <unistd.h>
#endif
#include <vector>

namespace mc264 {
namespace fsx {

namespace fs = std::filesystem;

// 内部字符串统一为 UTF-8。MSVC 的 fs::path(char*) 按 ANSI 解释，不能直接接收它。
inline std::wstring widenUtf8(std::string_view text) {
#ifdef _WIN32
    if (text.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                                      text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (n <= 0) return std::wstring(text.begin(), text.end());
    std::wstring out(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
                        static_cast<int>(text.size()), out.data(), n);
    return out;
#else
    return std::wstring(text.begin(), text.end());
#endif
}

inline std::string narrowUtf8(std::wstring_view text) {
#ifdef _WIN32
    if (text.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS,
                                      text.data(), static_cast<int>(text.size()),
                                      nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out(static_cast<std::size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(),
                        static_cast<int>(text.size()), out.data(), n, nullptr, nullptr);
    return out;
#else
    return std::string(text.begin(), text.end());
#endif
}

inline fs::path fromUtf8(std::string_view text) {
#ifdef _WIN32
    const std::u8string_view utf8(reinterpret_cast<const char8_t*>(text.data()), text.size());
    return fs::path(utf8);
#else
    return fs::path(text);
#endif
}

inline std::string toUtf8(const fs::path& path) {
#ifdef _WIN32
    const auto text = path.u8string();
    return std::string(reinterpret_cast<const char*>(text.data()), text.size());
#else
    return path.string();
#endif
}

inline std::string env(const std::string& key, const std::string& def = "") {
#ifdef _WIN32
    const std::wstring wideKey = widenUtf8(key);
    const wchar_t* v = ::_wgetenv(wideKey.c_str());
    return (v && *v) ? narrowUtf8(v) : def;
#else
    const char* v = std::getenv(key.c_str());
    return (v && *v) ? std::string(v) : def;
#endif
}
inline std::string home() {
#ifdef _WIN32
    std::string h = env("USERPROFILE");
    if (!h.empty()) return h;
    const std::string drive = env("HOMEDRIVE"), tail = env("HOMEPATH");
    return drive.empty() ? env("TEMP", "C:\\Temp") : drive + tail;
#else
    std::string h = env("HOME");
    if (!h.empty()) return h;
    const char* p = std::getenv("USER");
    return p ? std::string("/home/") + p : std::string("/tmp");
#endif
}

inline int processId() {
#ifdef _WIN32
    return ::_getpid();
#else
    return static_cast<int>(::getpid());
#endif
}

inline void setMode(const fs::path& p, uint32_t mode) {
#ifdef _WIN32
    // Windows 没有 Unix rwx 位；只映射只读属性，exe/dll 是否可执行由系统决定。
    (void)::_wchmod(p.c_str(), (mode & 0200) ? (_S_IREAD | _S_IWRITE) : _S_IREAD);
#else
    (void)::chmod(p.c_str(), mode & 0777);
#endif
}

inline bool localTime(const std::time_t& value, std::tm& out) {
#ifdef _WIN32
    return ::localtime_s(&out, &value) == 0;
#else
    return ::localtime_r(&value, &out) != nullptr;
#endif
}

inline bool isExecutable(const fs::path& p) {
    std::error_code ec;
#ifdef _WIN32
    return fs::is_regular_file(p, ec);
#else
    return fs::is_regular_file(p, ec) && ::access(p.c_str(), X_OK) == 0;
#endif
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
        if (it->is_regular_file(ec) && (ext.empty() || endsWith(toUtf8(it->path().filename()), ext))) ++n;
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
    if (ec) return fail("创建目录失败 " + toUtf8(p) + ": " + ec.message());
    return {};
}

[[nodiscard]] inline Status removeTree(const fs::path& p) {
    std::error_code ec;
    if (!fs::exists(p, ec)) return {};
    fs::remove_all(p, ec);
    if (ec) return fail("删除失败 " + toUtf8(p) + ": " + ec.message());
    return {};
}

inline uint32_t unixMode(const fs::path& p) {
#ifdef _WIN32
    struct _stat64 st{};
    if (::_wstat64(p.c_str(), &st) != 0) return 0100644;
    return (st.st_mode & _S_IWRITE) ? 0100644 : 0100444;
#else
    struct stat st{};
    if (::stat(p.c_str(), &st) != 0) return 0100644;
    uint32_t m = st.st_mode & 07777;
    return m ? m : 0100644;
#endif
}

[[nodiscard]] inline Status copyFile(const fs::path& src, const fs::path& dst, bool preserveMode = true) {
    std::error_code ec;
    fs::create_directories(dst.parent_path(), ec);
    if (!fs::copy_file(src, dst, fs::copy_options::overwrite_existing, ec) || ec)
        return fail("复制失败 " + toUtf8(src) + " -> " + toUtf8(dst) + ": " + ec.message());
    if (preserveMode) setMode(dst, unixMode(src));
    return {};
}

struct CopyStats { uint64_t files = 0, bytes = 0; };

// keep(relativePosixPath, isDir) -> true 表示保留；返回 false 且是目录时整棵子树跳过
[[nodiscard]] inline Status copyTree(const fs::path& src, const fs::path& dst,
                                     const std::function<bool(std::string_view, bool)>& keep,
                                     CopyStats& stats) {
    if (!isDir(src)) return fail("源目录不存在: " + toUtf8(src));
    if (auto r = makeDirs(dst); !r) return r;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(src, fs::directory_options::skip_permission_denied, ec), end;
         !ec && it != end; it.increment(ec)) {
        const fs::path& p = it->path();
        const fs::path relative = fs::relative(p, src, ec);
        std::string rel = toUtf8(relative);
        if (ec) return fail("计算相对路径失败: " + toUtf8(p));
#ifdef _WIN32
        std::replace(rel.begin(), rel.end(), '\\', '/');
#endif
        bool dir = it->is_directory(ec);
        if (!keep(rel, dir)) {
            if (dir) it.disable_recursion_pending();
            continue;
        }
        const fs::path target = dst / relative;
        if (dir) {
            if (auto r = makeDirs(target); !r) return r;
        } else {
            if (auto r = copyFile(p, target); !r) return r;
            ++stats.files;
            stats.bytes += fileSize(p);
        }
    }
    if (ec) return fail("遍历目录失败 " + toUtf8(src) + ": " + ec.message());
    return {};
}

// 非递归列出某目录下匹配扩展名的文件（排序后返回，保证 classpath 稳定）
inline std::vector<fs::path> listFiles(const fs::path& dir, const std::string& ext = "") {
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) return {};
    auto matched = std::views::filter([&ec, &ext](const fs::directory_entry& de) {
        return de.is_regular_file(ec) && (ext.empty() || endsWith(toUtf8(de.path().filename()), ext));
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
        return de.is_regular_file(ec) && (ext.empty() || endsWith(toUtf8(de.path().filename()), ext));
    });
    auto paths = std::views::transform([](const fs::directory_entry& de) { return de.path(); });
    auto out = fs::recursive_directory_iterator(dir, fs::directory_options::skip_permission_denied, ec)
             | matched | paths | std::ranges::to<std::vector>();
    std::ranges::sort(out);
    return out;
}

[[nodiscard]] inline Result<std::string> readText(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    if (!in) return fail("无法读取 " + toUtf8(p));
    std::string out;
    std::error_code ec;
    const auto sz = fs::file_size(p, ec);
    if (!ec) out.reserve(static_cast<std::size_t>(sz));
    out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    if (in.bad()) return fail("读取失败 " + toUtf8(p));
    return out;
}

[[nodiscard]] inline Status writeText(const fs::path& p, std::string_view text) {
    if (auto r = makeDirs(p.parent_path()); !r) return r;
    std::ofstream o(p, std::ios::binary | std::ios::trunc);
    if (!o) return fail("无法写入 " + toUtf8(p));
    o.write(text.data(), static_cast<std::streamsize>(text.size()));
    o.flush();
    if (!o) return fail("写文件失败 " + toUtf8(p));
    return {};
}

inline bool isWritableDir(const fs::path& p) {
    std::error_code ec;
    if (!fs::is_directory(p, ec)) return false;
#ifdef _WIN32
    return ::_waccess(p.c_str(), 2) == 0;
#else
    return ::access(p.c_str(), W_OK) == 0;
#endif
}

inline std::string relativePosix(const fs::path& root, const fs::path& p) {
    std::error_code ec;
    std::string out = toUtf8(fs::relative(p, root, ec));
#ifdef _WIN32
    std::replace(out.begin(), out.end(), '\\', '/');
#endif
    return out;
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
} // namespace mc264
