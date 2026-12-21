// downloader-test.cpp -- 离线下载核心测试 CLI（不依赖 Qt）
// 与旧的 Python 下载器 CLI 参数保持近似，便于 mock CDN 复用。
#include "launcher_core.hpp"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <thread>

namespace fs = std::filesystem;

namespace {

struct Args {
    fs::path mcDir;
    std::string version = "26.3";
    std::string mirror = "official";
    std::string components = "jar,libraries,assets,runtime";
    int jobs = 10;
    bool verify = false;
    bool list = false;
    bool latest = false;
    bool snapshots = false;
    size_t limit = 0;
    int cancelAfterMs = 0;
};

std::string escape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default: out += c; break;
        }
    }
    return out;
}

std::vector<std::string> splitComps(const std::string& s) {
    std::vector<std::string> out;
    size_t begin = 0;
    while (begin <= s.size()) {
        const size_t end = s.find(',', begin);
        const std::string part = s.substr(begin, end == std::string::npos ? std::string::npos : end - begin);
        if (!part.empty()) out.push_back(part);
        if (end == std::string::npos) break;
        begin = end + 1;
    }
    return out;
}

// 解析命令行；失败时把中文说明写进 msg（供 main 打印到 stderr）
bool parseArgs(int argc, char** argv, Args& a, std::string& msg) {
    for (int i = 1; i < argc; ++i) {
        const std::string k = argv[i];
        auto need = [&](const char* name) -> const char* {
            if (i + 1 >= argc) { msg = std::string("缺少参数值: ") + name; return nullptr; }
            return argv[++i];
        };
        if (k == "--mc-dir") {
            const char* v = need("--mc-dir");
            if (!v) return false;
            a.mcDir = mc264::fsx::fromUtf8(v);
        } else if (k == "--version") {
            const char* v = need("--version");
            if (!v) return false;
            a.version = v;
        } else if (k == "--mirror") {
            const char* v = need("--mirror");
            if (!v) return false;
            a.mirror = v;
        } else if (k == "--base-url") {
            const char* v = need("--base-url");
            if (!v) return false;
            a.mirror = v;
        } else if (k == "--components") {
            const char* v = need("--components");
            if (!v) return false;
            a.components = v;
        } else if (k == "--jobs") {
            const char* v = need("--jobs");
            if (!v) return false;
            a.jobs = std::max(1, std::atoi(v));
        } else if (k == "--limit") {
            const char* v = need("--limit");
            if (!v) return false;
            a.limit = static_cast<size_t>(std::max(0, std::atoi(v)));
        } else if (k == "--cancel-after-ms") {
            const char* v = need("--cancel-after-ms");
            if (!v) return false;
            a.cancelAfterMs = std::max(0, std::atoi(v));
        } else if (k == "--verify") {
            a.verify = true;
        } else if (k == "--list-versions") {
            a.list = true;
        } else if (k == "--latest-snapshot") {
            a.latest = true;
        } else if (k == "--snapshots") {
            a.snapshots = true;
        } else {
            msg = "未知参数: " + k;
            return false;
        }
    }
    if (a.mcDir.empty()) { msg = "必须指定 --mc-dir"; return false; }
    return true;
}

}  // namespace

int downloaderMain(int argc, char** argv) {
    Args a;
    std::string argErr;
    if (!parseArgs(argc, argv, a, argErr)) {
        std::cerr << argErr << "\n";
        return 2;
    }

    const fs::path root = a.mcDir.parent_path().empty() ? fs::path(".") : a.mcDir.parent_path();
    mc264::core::Layout l = mc264::core::Layout::at(root, mc264::fsx::toUtf8(a.mcDir));
    if (auto r = l.ensure(); !r) {
        std::cerr << "创建目录失败: " << r.error() << "\n";
        return 2;
    }
    mc264::core::Config c;
    c.version = a.version;
    c.mirror = a.mirror;
    c.arch = mc264::core::detectArch();
    c.jobs = a.jobs;
    c.components = splitComps(a.components);

    const fs::path cache = l.configDir / "cache";
    if (a.latest) {
        auto id = mc264::core::latestSnapshot(a.mirror, cache);
        if (!id) {
            std::cerr << id.error() << "\n";
            return 2;
        }
        std::cout << "{\"version\":\"" << escape(*id) << "\"}\n";
        return 0;
    }
    if (a.list) {
        auto versRes = mc264::core::onlineVersions(a.mirror, cache, a.snapshots, 0);
        if (!versRes) {
            std::cerr << versRes.error() << "\n";
            return 2;
        }
        const auto& vers = *versRes;
        std::cout << "{\"versions\":[";
        for (size_t i = 0; i < vers.size(); ++i) {
            if (i) std::cout << ",";
            std::cout << "\"" << escape(vers[i]) << "\"";
        }
        std::cout << "]}\n";
        return 0;
    }

    // 取消令牌：std::stop_source。计时器用局部 jthread 持有，作用域结束 join，
    // 正好等取消计时器跑完；比 detach + shared_ptr<atomic_bool> 少一层共享状态。
    std::stop_source cancelSrc;
    std::jthread canceller;
    if (a.cancelAfterMs > 0) {
        canceller = std::jthread([&cancelSrc, ms = a.cancelAfterMs](std::stop_token) {
            std::this_thread::sleep_for(std::chrono::milliseconds(ms));
            cancelSrc.request_stop();
        });
    }

    mc264::core::DownloadOptions opt;
    opt.mode = a.verify ? mc264::core::DownloadMode::Verify : mc264::core::DownloadMode::Install;
    opt.limit = a.limit;
    auto progress = [](const mc264::core::DownloadProgress& p) {
        std::cout << "{\"stage\":\"" << escape(p.stage) << "\",\"done\":" << p.done
                  << ",\"total\":" << p.total << ",\"label\":\"" << escape(p.label)
                  << "\",\"ok\":" << (p.ok ? "true" : "false") << ",\"note\":\""
                  << escape(p.note) << "\"}\n";
        std::cout.flush();
    };
    const auto result =
        mc264::core::downloadAll(l, c, progress, opt, cancelSrc.get_token());

    if (result.cancelled) {
        std::cout << "{\"stage\":\"cancelled\"}\n";
        return 4;
    }
    std::cout << "{\"stage\":\"done\",\"ok\":" << (result.ok ? "true" : "false")
              << ",\"checked\":" << result.checked << ",\"bad\":" << result.bad
              << ",\"downloaded\":" << result.downloaded << ",\"cached\":" << result.cached
              << ",\"failed\":" << result.failed << ",\"error\":\"" << escape(result.error)
              << "\"}\n";
    return result.ok ? 0 : 1;
}

#ifdef _WIN32
int wmain(int argc, wchar_t** argv) {
    SetConsoleOutputCP(CP_UTF8);
    std::vector<std::string> utf8;
    std::vector<char*> args;
    utf8.reserve(argc);
    args.reserve(argc + 1);
    for (int i = 0; i < argc; ++i) utf8.push_back(mc264::proc::narrow(argv[i]));
    for (auto& arg : utf8) args.push_back(arg.data());
    args.push_back(nullptr);
    return downloaderMain(argc, args.data());
}
#else
int main(int argc, char** argv) { return downloaderMain(argc, argv); }
#endif
