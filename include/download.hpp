// download.hpp -- 用系统 curl 下载文件 + 自实现 SHA1 校验 + 并发任务池
// 只依赖: C++ 标准库、操作系统进程 API、系统 curl CLI
//
// 取消模型：全链路用 std::stop_token（可拷贝、轻量、语义标准），
// 线程池用 std::jthread，作用域结束自动 request_stop + join。
#pragma once

#include "fs_util.hpp"
#include "mini_json.hpp"
#include "process.hpp"
#include "result.hpp"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <vector>
#ifndef _WIN32
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace mc264::dl {

namespace fs = std::filesystem;

// ------------------------------------------------------------ 错误分类 ----
// 下载链路要能区分「用户取消」和「真的失败」：UI 取消显示“已取消”，CLI 退出码 4。
enum class DlErrorKind { Cancelled, Network, HashMismatch, Io, Timeout };

struct DlError {
    DlErrorKind kind = DlErrorKind::Io;
    std::string message;    // 面向用户的中文消息，与旧版逐字一致
    int curlExit = -1;      // 仅 Network / Timeout 有意义
};

using DlResult = std::expected<void, DlError>;

inline std::unexpected<DlError> dlFail(DlErrorKind kind, std::string msg, int curlExit = -1) {
    return std::unexpected(DlError{kind, std::move(msg), curlExit});
}

// ------------------------------------------------------------------ SHA1 ----
class Sha1 {
public:
    Sha1() { reset(); }
    // 流式状态：拷贝会静默复制“半个摘要”，直接禁掉
    Sha1(const Sha1&) = delete;
    Sha1& operator=(const Sha1&) = delete;

    void reset() {
        h_[0] = 0x67452301; h_[1] = 0xEFCDAB89; h_[2] = 0x98BADCFE;
        h_[3] = 0x10325476; h_[4] = 0xC3D2E1F0;
        total_ = 0; bufLen_ = 0;
    }
    void update(std::span<const std::uint8_t> data) {
        const std::uint8_t* p = data.data();
        std::size_t len = data.size();
        total_ += len;
        while (len) {
            const std::size_t take = std::min(len, sizeof(buf_) - bufLen_);
            std::memcpy(buf_ + bufLen_, p, take);
            bufLen_ += take; p += take; len -= take;
            if (bufLen_ == sizeof(buf_)) { compress(h_, buf_); bufLen_ = 0; }
        }
    }
    // 幂等：在状态的副本上做 padding，不改对象本身（旧版调两次结果就错）
    [[nodiscard]] std::string hex() const {
        std::uint32_t h[5];
        std::memcpy(h, h_, sizeof h);
        std::uint8_t buf[64];
        std::memcpy(buf, buf_, sizeof buf);
        std::size_t bufLen = bufLen_;
        const std::uint64_t bits = total_ * 8;

        buf[bufLen++] = 0x80;
        if (bufLen > 56) {
            std::memset(buf + bufLen, 0, 64 - bufLen);
            compress(h, buf);
            bufLen = 0;
        }
        std::memset(buf + bufLen, 0, 56 - bufLen);
        for (int i = 0; i < 8; ++i)
            buf[56 + i] = static_cast<std::uint8_t>(bits >> (56 - 8 * i));
        compress(h, buf);

        char out[41];
        for (int i = 0; i < 5; ++i) std::snprintf(out + i * 8, 9, "%08x", h[i]);
        out[40] = '\0';
        return out;
    }

    [[nodiscard]] static Result<std::string> ofFile(const fs::path& p) {
        std::ifstream in(p, std::ios::binary);
        if (!in) return mc264::fail("无法读取 " + mc264::fsx::toUtf8(p));
        Sha1 s;
        std::vector<std::uint8_t> buf(1 << 20);
        while (in) {
            in.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
            const std::size_t n = static_cast<std::size_t>(in.gcount());
            if (n) s.update(std::span<const std::uint8_t>(buf.data(), n));
        }
        return s.hex();
    }

private:
    static std::uint32_t rol(std::uint32_t v, int b) { return (v << b) | (v >> (32 - b)); }
    static void compress(std::uint32_t h[5], const std::uint8_t* p) {
        std::uint32_t w[80];
        for (int i = 0; i < 16; ++i)
            w[i] = (static_cast<std::uint32_t>(p[i * 4]) << 24) | (static_cast<std::uint32_t>(p[i * 4 + 1]) << 16) |
                   (static_cast<std::uint32_t>(p[i * 4 + 2]) << 8) | p[i * 4 + 3];
        for (int i = 16; i < 80; ++i) w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        std::uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
        for (int i = 0; i < 80; ++i) {
            std::uint32_t f, k;
            if (i < 20) { f = (b & c) | ((~b) & d); k = 0x5A827999; }
            else if (i < 40) { f = b ^ c ^ d; k = 0x6ED9EBA1; }
            else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDC; }
            else { f = b ^ c ^ d; k = 0xCA62C1D6; }
            const std::uint32_t t = rol(a, 5) + f + e + k + w[i];
            e = d; d = c; c = rol(b, 30); b = a; a = t;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
    }
    std::uint32_t h_[5]{};
    std::uint64_t total_ = 0;
    std::size_t bufLen_ = 0;
    std::uint8_t buf_[64]{};
};

// expected 为空表示“只要求文件存在”，不算哈希。
[[nodiscard]] inline Result<bool> sha1Matches(const fs::path& p, std::string_view expected) {
    if (expected.empty()) return mc264::fsx::isFile(p);
    auto got = Sha1::ofFile(p);
    if (!got) return mc264::fail(got.error());
    if (got->size() != expected.size()) return false;
    for (std::size_t i = 0; i < got->size(); ++i) {
        const char a = static_cast<char>(std::tolower(static_cast<unsigned char>((*got)[i])));
        const char b = static_cast<char>(std::tolower(static_cast<unsigned char>(expected[i])));
        if (a != b) return false;
    }
    return true;
}

// ------------------------------------------------------------- 镜像替换 ----
inline std::string mirrorUrl(const std::string& url, const std::string& mirror) {
    if (mirror.empty() || mirror == "official") return url;
    // 自定义镜像（含离线自测的 mock CDN）：保留官方 URL 的 path，只替换 host
    if (mirror.rfind("http://", 0) == 0 || mirror.rfind("https://", 0) == 0) {
        std::string base = mirror;
        while (!base.empty() && base.back() == '/') base.pop_back();
        const std::size_t scheme = url.find("://");
        if (scheme == std::string::npos) return url;
        const std::size_t path = url.find('/', scheme + 3);
        if (path == std::string::npos) return base;
        return base + url.substr(path);
    }
    if (mirror == "bmclapi") {
        struct Rule { const char* from; const char* to; };
        static const Rule rules[] = {
            {"https://piston-meta.mojang.com/", "https://bmclapi2.bangbang93.com/"},
            {"https://piston-data.mojang.com/", "https://bmclapi2.bangbang93.com/"},
            {"https://launchermeta.mojang.com/", "https://bmclapi2.bangbang93.com/"},
            {"https://libraries.minecraft.net/", "https://bmclapi2.bangbang93.com/maven/"},
            {"https://resources.download.minecraft.net/", "https://bmclapi2.bangbang93.com/assets/"},
            // NeoForge / Forge 的 maven（bmclapi 的 /maven/ 同时镜像这两家）
            {"https://maven.neoforged.net/releases/", "https://bmclapi2.bangbang93.com/maven/"},
            {"https://maven.minecraftforge.net/", "https://bmclapi2.bangbang93.com/maven/"},
        };
        for (const auto& r : rules) {
            const std::string f(r.from);
            if (url.rfind(f, 0) == 0) return std::string(r.to) + url.substr(f.size());
        }
    }
    return url;
}

// ------------------------------------------------------------- curl 后端 ----
// 不经过 shell；POSIX 用 fork/exec，Windows 用 CreateProcessW。取消会结束 curl。
inline DlResult curlGet(std::string_view url, const fs::path& dest, int timeout,
                        std::stop_token stop = {}) {
    const std::string u(url);
    const std::string t = std::to_string(timeout);
    std::vector<std::string> a = {
        "curl", "-fL", "-sS", "--retry", "2", "--retry-delay", "1",
        "--connect-timeout", "10", "--max-time", t,
        "-A", "mc264-fetch/1.0", "-o", mc264::fsx::toUtf8(dest),
    };
    // 回环地址是离线自测/自建镜像，系统代理会把它转成 502，显式绕过。
    if (u.find("127.0.0.1") != std::string::npos || u.find("localhost") != std::string::npos) {
        a.push_back("--noproxy");
        a.push_back("*");
    }
    a.push_back(u);

#ifdef _WIN32
    auto ran = mc264::proc::run(a, std::max(1, timeout) + 15, stop);
    if (ran.cancelled || stop.stop_requested()) return dlFail(DlErrorKind::Cancelled, "已取消");
    if (ran.timedOut) return dlFail(DlErrorKind::Timeout, "curl 超时: " + u);
    if (!ran.error.empty()) return dlFail(DlErrorKind::Io, ran.error);
    if (ran.exitCode != 0) {
        std::string detail = ran.output;
        while (!detail.empty() && (detail.back() == '\r' || detail.back() == '\n')) detail.pop_back();
        if (detail.size() > 500) detail = detail.substr(detail.size() - 500);
        return dlFail(DlErrorKind::Network,
                      "curl 失败 (exit=" + std::to_string(ran.exitCode) + "): " + u +
                      (detail.empty() ? "" : "\n" + detail), ran.exitCode);
    }
    return {};
#else
    std::vector<char*> av;
    av.reserve(a.size() + 1);
    for (auto& s : a) av.push_back(s.data());
    av.push_back(nullptr);

    const pid_t pid = ::fork();
    if (pid < 0) return dlFail(DlErrorKind::Io, "fork 失败");
    if (pid == 0) {
        ::execvp("curl", av.data());
        ::_exit(127);
    }

    auto sleepBrief = [] { std::this_thread::sleep_for(std::chrono::milliseconds(10)); };
    auto killAndReap = [&](int sig) {
        ::kill(pid, sig);
        int st = 0;
        while (true) {
            const pid_t r = ::waitpid(pid, &st, WNOHANG);
            if (r == pid || (r < 0 && errno != EINTR)) return;
            sleepBrief();
        }
    };

    int st = 0;
    const auto hardDeadline = std::chrono::steady_clock::now() +
                              std::chrono::seconds(std::max(1, timeout) + 15);
    while (true) {
        const pid_t r = ::waitpid(pid, &st, WNOHANG);
        if (r == pid) break;
        if (r < 0 && errno != EINTR) return dlFail(DlErrorKind::Io, "等待 curl 失败");
        if (stop.stop_requested()) {
            ::kill(pid, SIGTERM);
            const auto stopBy = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
            while (std::chrono::steady_clock::now() < stopBy) {
                const pid_t rr = ::waitpid(pid, &st, WNOHANG);
                if (rr == pid) break;
                if (rr < 0 && errno != EINTR) break;
                sleepBrief();
            }
            const pid_t rr = ::waitpid(pid, &st, WNOHANG);
            if (rr == 0) killAndReap(SIGKILL);
            return dlFail(DlErrorKind::Cancelled, "已取消");
        }
        if (std::chrono::steady_clock::now() > hardDeadline) {
            killAndReap(SIGKILL);
            return dlFail(DlErrorKind::Timeout, "curl 超时: " + u, -1);
        }
        sleepBrief();
    }
    if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) {
        if (stop.stop_requested()) return dlFail(DlErrorKind::Cancelled, "已取消");
        const int code = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
        return dlFail(DlErrorKind::Network,
                      "curl 失败 (exit=" + std::to_string(code) + "): " + u, code);
    }
    return {};
#endif
}

// 元数据临时文件：pid + 进程内原子序号 + URL hash。
// 同一进程多线程抓同一个 URL 时也不会写同一个 .tmp。
inline fs::path metaTempPath(const fs::path& cacheDir, const std::string& url) {
    static std::atomic<std::uint64_t> seq{0};
    return cacheDir / ("meta-" + std::to_string(mc264::fsx::processId()) + "-" +
                       std::to_string(seq.fetch_add(1, std::memory_order_relaxed)) + "-" +
                       std::to_string(std::hash<std::string>{}(url)) + ".tmp");
}

[[nodiscard]] inline Result<std::string> fetchText(std::string_view url, std::string_view mirror,
                                                   const fs::path& cacheDir, int timeout,
                                                   std::stop_token stop = {}) {
    std::error_code ec;
    fs::create_directories(cacheDir, ec);
    const fs::path tmp = metaTempPath(cacheDir, std::string(url));
    if (auto r = curlGet(mirrorUrl(std::string(url), std::string(mirror)), tmp, timeout, stop); !r) {
        fs::remove(tmp, ec);
        return mc264::fail(r.error().message);
    }
    auto text = mc264::fsx::readText(tmp);
    fs::remove(tmp, ec);
    if (!text) return mc264::fail(text.error());
    return std::move(*text);
}

struct Task {
    std::string url;
    fs::path dest;
    std::string sha1;
    std::uint32_t mode = 0644;
    std::string label;
};

struct TaskProgress {
    std::size_t done = 0;
    std::size_t total = 0;
    std::string label;
    std::string note;
    bool ok = false;
};

using ProgressCb = std::function<void(const TaskProgress&)>;

struct FetchOutcome {
    bool cached = false;   // 命中本地已有文件（未真正下载）
};

// 与 dl::DlResult 同一套错误负载：runTasks 靠 kind == Cancelled 判断“用户取消”
using FetchResult = std::expected<FetchOutcome, DlError>;

[[nodiscard]] inline FetchResult fetchOne(const Task& t, std::string_view mirror,
                                                   int timeout, bool onlyMissing,
                                                   std::stop_token stop = {}) {
    if (onlyMissing && mc264::fsx::isFile(t.dest)) {
        auto m = sha1Matches(t.dest, t.sha1);
        if (m && *m) return FetchOutcome{true};
    }
    std::error_code ec;
    fs::create_directories(t.dest.parent_path(), ec);
    fs::path part = t.dest;
    part += ".part";
    fs::remove(part, ec);

    if (auto r = curlGet(mirrorUrl(t.url, std::string(mirror)), part, timeout, stop); !r) {
        fs::remove(part, ec);
        return std::unexpected(r.error());
    }
    auto m = sha1Matches(part, t.sha1);
    if (!m || !*m) {
        fs::remove(part, ec);
        return dlFail(DlErrorKind::HashMismatch, "SHA1 校验失败: " + mc264::fsx::toUtf8(t.dest));
    }
    fs::rename(part, t.dest, ec);
    if (ec) {
        fs::remove(part, ec);
        return dlFail(DlErrorKind::Io, "重命名失败: " + mc264::fsx::toUtf8(t.dest));
    }
    mc264::fsx::setMode(t.dest, t.mode);
    return FetchOutcome{false};
}

// ------------------------------------------------------------- 本地探测 ----
enum class ProbeState { Ok, Missing, Bad, Error };

// 只读本地文件，不联网；verify 先并行探测，避免对几万个 assets 单线程重复算 SHA1。
inline ProbeState probeFile(const Task& t) {
    if (!mc264::fsx::isFile(t.dest)) return ProbeState::Missing;
    if (t.sha1.empty()) return ProbeState::Ok;
    auto m = sha1Matches(t.dest, t.sha1);
    if (!m) return ProbeState::Error;
    return *m ? ProbeState::Ok : ProbeState::Bad;
}

struct ProbeResult {
    std::vector<Task> broken;
    std::size_t checked = 0;
    std::size_t bad = 0;
    bool cancelled = false;
};

using ProbeCb = std::function<void(std::size_t checked, std::size_t total, std::size_t bad)>;

[[nodiscard]] inline ProbeResult probeTasks(std::span<const Task> tasks, std::size_t jobs,
                                            std::stop_token stop = {}, const ProbeCb& cb = {}) {
    ProbeResult result;
    if (tasks.empty()) return result;
    std::atomic<std::size_t> next{0}, done{0}, bad{0};
    std::atomic<bool> abort{false};
    std::mutex mtx;
    jobs = std::max<std::size_t>(1, std::min<std::size_t>(jobs, 16));
    {
        // jthread 池：作用域结束自动 request_stop + join，不用手工 join
        std::vector<std::jthread> pool;
        for (std::size_t k = 0; k < jobs; ++k) {
            pool.emplace_back([&](std::stop_token) {
                while (!stop.stop_requested() && !abort.load(std::memory_order_relaxed)) {
                    const std::size_t i = next.fetch_add(1);
                    if (i >= tasks.size()) break;
                    const Task& t = tasks[i];
                    if (probeFile(t) != ProbeState::Ok) {
                        bad.fetch_add(1);
                        std::lock_guard<std::mutex> lk(mtx);
                        result.broken.push_back(t);
                    }
                    const std::size_t d = done.fetch_add(1) + 1;
                    if (cb && (d % 200 == 0 || d == tasks.size())) {
                        std::lock_guard<std::mutex> lk(mtx);
                        cb(d, tasks.size(), bad.load());
                    }
                }
            });
        }
    }
    result.checked = done.load();
    result.bad = bad.load();
    result.cancelled = stop.stop_requested() || abort.load();
    return result;
}

struct RunOutcome {
    std::size_t failed = 0;
    std::vector<std::string> failures;
    bool cancelled = false;
};

// 并发任务池。cancelled 置位后不再领取新任务，并杀掉正在跑的 curl。
[[nodiscard]] inline RunOutcome runTasks(std::span<const Task> tasks, std::string_view mirror,
                                         std::size_t jobs, int timeout, bool onlyMissing,
                                         const ProgressCb& cb = {}, std::stop_token stop = {}) {
    RunOutcome out;
    if (tasks.empty()) return out;
    std::atomic<std::size_t> next{0}, done{0}, failed{0};
    std::atomic<bool> abort{false};
    std::mutex mtx;
    jobs = std::max<std::size_t>(1, std::min<std::size_t>(jobs, 16));
    {
        std::vector<std::jthread> pool;
        for (std::size_t k = 0; k < jobs; ++k) {
            pool.emplace_back([&](std::stop_token) {
                while (!stop.stop_requested() && !abort.load(std::memory_order_relaxed)) {
                    const std::size_t i = next.fetch_add(1);
                    if (i >= tasks.size()) break;
                    const Task& t = tasks[i];
                    auto r = fetchOne(t, mirror, timeout, onlyMissing, stop);
                    if (!r && r.error().kind == DlErrorKind::Cancelled) {
                        abort.store(true, std::memory_order_relaxed);
                        break;
                    }
                    const std::size_t d = done.fetch_add(1) + 1;
                    TaskProgress p;
                    p.done = d;
                    p.total = tasks.size();
                    p.label = t.label;
                    p.ok = r.has_value();
                    if (!r) p.note = r.error().message;
                    else if (r->cached) p.note = "cached";
                    if (!r) {
                        failed.fetch_add(1);
                        std::lock_guard<std::mutex> lk(mtx);
                        out.failures.push_back(t.label + ": " + r.error().message);
                    }
                    // 进度回调仍在 mutex 内串行调用：回调会碰 UI 队列，不能并发
                    if (cb) {
                        std::lock_guard<std::mutex> lk(mtx);
                        cb(p);
                    }
                }
            });
        }
    }
    out.failed = failed.load();
    out.cancelled = stop.stop_requested() || abort.load();
    return out;
}

} // namespace mc264::dl
