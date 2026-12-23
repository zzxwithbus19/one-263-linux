// mc264_core.cpp -- mc264 核心的命令行后端：给 C#（Avalonia）界面当"大脑"
//
// 形态：mc264-core <命令> [参数]   一行一个 JSON；长任务（下载）先吐若干
//       {"event":"progress",...} 行，最后一行是结果 {"ok":bool,...}。
// 界面层（ui/，C# + Avalonia）用 Process 跑它、按行读 stdout，不做任何 native 互操作，
// 这样核心（launcher_core / download / modrinth）与它的 196 项单测原样复用。
//
// 数据根：--root 指定；否则用可执行文件所在目录（装进只读位置时退回 XDG 数据目录）。
// 取消：收到 SIGINT / SIGTERM 时把 stop_token 置位，下载线程会杀掉在跑的 curl 后退出。
#include "launcher_core.hpp"
#include "modrinth.hpp"

#include <algorithm>
#include <csignal>
#include <cstdio>
#include <map>
#include <mutex>
#include <optional>
#include <print>
#include <span>
#include <stop_token>
#include <string>
#include <vector>
#ifndef _WIN32
#include <unistd.h>
#endif

namespace core = mc264::core;
namespace mr = mc264::modrinth;
namespace fs = std::filesystem;
using mc264::JValue;

static std::mutex g_out;
static std::stop_source g_stop;

// 行协议要求一行一个 JSON；mini_json 的 jsonDump 只会美化输出，这里自己压成单行
static std::string compactDump(const JValue& v) {
    std::string out;
    auto rec = [&](const auto& self, const JValue& x) -> void {
        switch (x.t) {
            case JValue::T::Null: out += "null"; break;
            case JValue::T::Bool: out += x.b ? "true" : "false"; break;
            case JValue::T::Number: mc264::detail::appendNumber(out, x.n); break;
            case JValue::T::String: out += "\"" + mc264::detail::escape(x.s) + "\""; break;
            case JValue::T::Array:
                out += '[';
                for (std::size_t i = 0; i < x.a.size(); ++i) {
                    if (i) out += ',';
                    self(self, x.a[i]);
                }
                out += ']';
                break;
            case JValue::T::Object:
                out += '{';
                for (std::size_t i = 0; i < x.o.size(); ++i) {
                    if (i) out += ',';
                    out += "\"" + mc264::detail::escape(x.o[i].first) + "\":";
                    self(self, x.o[i].second);
                }
                out += '}';
                break;
        }
    };
    rec(rec, v);
    return out;
}

static void emit(const JValue& v) {
    std::lock_guard<std::mutex> lk(g_out);
    std::println("{}", compactDump(v));
    std::fflush(stdout);
}

static JValue obj() { return JValue::objectV(); }
static JValue str(std::string s) { return JValue::stringV(std::move(s)); }
static JValue num(double d) { return JValue::numberV(d); }
static JValue boolean(bool b) { return JValue::booleanV(b); }
static JValue strArray(const std::vector<std::string>& v) {
    JValue a = JValue::arrayV();
    for (const auto& s : v) a.push(str(s));
    return a;
}

static JValue okResult(JValue data = obj()) {
    data.set("ok", boolean(true));
    return data;
}
static int failResult(const std::string& msg, JValue extra = obj()) {
    extra.set("ok", boolean(false));
    extra.set("error", str(msg));
    emit(extra);
    return 1;
}

static void onCancelSignal(int) { g_stop.request_stop(); }

// ---------------------------------------------------------------- 参数解析 ----
struct Args {
    std::vector<std::string> pos;
    std::map<std::string, std::string> opt;

    std::string get(const std::string& k, const std::string& def = "") const {
        const auto it = opt.find(k);
        return it == opt.end() ? def : it->second;
    }
    bool has(const std::string& k) const { return opt.contains(k); }
};

// --key value / --key=value / --flag / 位置参数
static Args parseArgs(int argc, char** argv, int from) {
    Args a;
    for (int i = from; i < argc; ++i) {
        std::string s = argv[i];
        if (s.starts_with("--")) {
            s.erase(0, 2);
            const auto eq = s.find('=');
            if (eq != std::string::npos) {
                a.opt[s.substr(0, eq)] = s.substr(eq + 1);
            } else if (i + 1 < argc && !std::string(argv[i + 1]).starts_with("--")) {
                a.opt[s] = argv[++i];
            } else {
                a.opt[s] = "1";
            }
        } else {
            a.pos.push_back(std::move(s));
        }
    }
    return a;
}

// ------------------------------------------------------------------ 上下文 ----
struct Ctx {
    fs::path root;
    core::Layout layout;
    core::Config cfg;
};

static std::string pathText(const fs::path& path) { return mc264::fsx::toUtf8(path); }

static fs::path pickRoot(const std::string& explicitRoot) {
    if (!explicitRoot.empty()) return mc264::safe::normalize(mc264::fsx::fromUtf8(explicitRoot));
    const std::string envRoot = mc264::fsx::env("MC264_ROOT");
    if (!envRoot.empty()) return mc264::safe::normalize(mc264::fsx::fromUtf8(envRoot));
    std::error_code ec;
#ifdef _WIN32
    std::wstring exeBuf(32768, L'\0');
    const DWORD len = GetModuleFileNameW(nullptr, exeBuf.data(), static_cast<DWORD>(exeBuf.size()));
    exeBuf.resize(len);
    const fs::path dir = len ? fs::path(exeBuf).parent_path() : fs::current_path();
    if (mc264::fsx::isWritableDir(dir)) return mc264::safe::normalize(dir);
    const std::string local = mc264::fsx::env("LOCALAPPDATA");
    return mc264::safe::normalize((local.empty() ? mc264::fsx::fromUtf8(mc264::fsx::home()) / "AppData" / "Local"
                                                : mc264::fsx::fromUtf8(local)) / "mc264");
#else
    const fs::path exe = fs::read_symlink("/proc/self/exe", ec);
    fs::path dir = ec ? fs::current_path() : exe.parent_path();
    fs::create_directories(dir, ec);
    if (!ec && mc264::fsx::isWritableDir(dir)) return mc264::safe::normalize(dir);
    const std::string xdg = mc264::fsx::env("XDG_DATA_HOME");
    const fs::path base = xdg.empty() ? mc264::fsx::fromUtf8(mc264::fsx::home()) / ".local" / "share"
                                      : mc264::fsx::fromUtf8(xdg);
    return mc264::safe::normalize(base / "mc264");
#endif
}

static int initCtx(Ctx& c, const std::string& explicitRoot) {
    c.root = pickRoot(explicitRoot);
    std::error_code ec;
    fs::create_directories(c.root, ec);
    c.layout = core::Layout::at(c.root);
    (void)c.cfg.load(c.layout.configFile);  // 缺失 = 首次运行
    // 配置里存过游戏目录：能写且过守卫才用，否则回退到默认的 <数据根>/minecraft
    if (!c.cfg.gameDir.empty()) {
        core::Layout cand = core::Layout::at(c.root, c.cfg.gameDir);
        if (cand.writable()) c.layout = cand;
        else c.cfg.gameDir.clear();
    }
    if (auto r = c.layout.ensure(); !r) return failResult("路径被拒绝: " + r.error());
    return 0;
}

// JSON merge patch：对象递归、其它类型整体替换、null 表示删键
static void mergePatch(JValue& dst, const JValue& patch) {
    if (!patch.isObject()) {
        dst = patch;
        return;
    }
    if (!dst.isObject()) dst = obj();
    for (const auto& [k, v] : patch.object()) {
        if (v.isNull()) {
            std::erase_if(dst.o, [&](const auto& kv) { return kv.first == k; });
            continue;
        }
        JValue* cur = nullptr;
        for (auto& kv : dst.o)
            if (kv.first == k) { cur = &kv.second; break; }
        if (cur && cur->isObject() && v.isObject()) mergePatch(*cur, v);
        else dst.set(k, v);
    }
}

static int applyPatch(Ctx& c, const std::string& patchText) {
    if (patchText.empty()) return 0;
    auto p = mc264::parseJson(patchText);
    if (!p) return failResult("配置补丁不是合法 JSON: " + p.error());
    JValue merged = c.cfg.toJson();
    mergePatch(merged, *p);
    c.cfg = core::Config::fromJson(merged);
    c.cfg.normalize();
    if (auto r = c.cfg.save(c.layout.configFile); !r) return failResult("保存配置失败: " + r.error());
    return 0;
}

// ------------------------------------------------------------- JSON 片段 ----
static JValue layoutJson(const Ctx& c) {
    JValue j = obj();
    j.set("root", str(pathText(c.root)));
    j.set("appDir", str(pathText(c.layout.appDir)));
    j.set("gameDir", str(pathText(c.layout.gameDir)));
    j.set("configFile", str(pathText(c.layout.configFile)));
    j.set("versionsDir", str(pathText(c.layout.versionsDir)));
    j.set("librariesDir", str(pathText(c.layout.librariesDir)));
    j.set("assetsDir", str(pathText(c.layout.assetsDir)));
    j.set("isolated", str(pathText(core::isolatedGameDir(c.layout, c.cfg))));
    j.set("trashDir", str(pathText(core::trashRoot(c.layout))));
    j.set("noteDir", str(pathText(c.layout.gameDir / "note")));
    j.set("cacheDir", str(pathText(c.layout.configDir / "cache")));
    return j;
}

static JValue javaJson(const core::JavaInfo& j) {
    JValue o = obj();
    o.set("path", str(pathText(j.path)));
    o.set("version", str(j.version));
    o.set("source", str(j.source));
    o.set("major", num(j.major));
    o.set("valid", boolean(j.valid));
    return o;
}

static JValue configJson(const core::Config& c) {
    JValue j = c.toJson();
    j.set("versionDir", str(core::versionDirName(c)));
    return j;
}

// 本地已装版本：versions/ 下带同名 json 的目录
static JValue localVersions(const Ctx& c) {
    JValue arr = JValue::arrayV();
    const std::string current = core::effectiveVersionId(c.layout, c.cfg);
    for (const auto& id : core::availableVersions(c.layout)) {
        const auto plus = id.find('+');
        JValue v = obj();
        v.set("id", str(id));
        v.set("base", str(core::baseGameVersion(id)));
        v.set("loader", str(plus == std::string::npos ? "" : id.substr(plus + 1)));
        v.set("javaMajor", num(core::requiredJavaMajor(c.layout, id)));
        v.set("jar", boolean(mc264::fsx::isFile(c.layout.versionJar(core::baseGameVersion(id)))));
        v.set("size", num(static_cast<double>(mc264::fsx::dirSize(c.layout.versionDir(id)))));
        v.set("current", boolean(id == current));
        arr.push(std::move(v));
    }
    for (const auto& pi : core::prismInstances()) {
        JValue v = obj();
        v.set("id", str(pi.id));
        v.set("name", str(pi.name));
        v.set("prism", boolean(true));
        v.set("base", str(pi.mcVersion));
        v.set("loader", str(pi.loader));
        v.set("loaderVersion", str(pi.loaderVersion));
        v.set("javaMajor", num(core::requiredJavaMajor(c.layout, pi.id)));
        v.set("jar", boolean(true));
        v.set("size", num(static_cast<double>(mc264::fsx::dirSize(pi.dir))));
        v.set("current", boolean(pi.id == current));
        arr.push(std::move(v));
    }
    return arr;
}

static JValue entryJson(const core::LocalEntry& e, const std::string& group) {
    JValue o = obj();
    o.set("path", str(pathText(e.path)));
    o.set("name", str(e.name));
    o.set("group", str(group));
    o.set("enabled", boolean(e.enabled));
    o.set("isDir", boolean(e.isDir));
    o.set("size", num(static_cast<double>(e.size)));
    return o;
}

static JValue progressJson(const core::DownloadProgress& p) {
    JValue j = obj();
    j.set("event", str("progress"));
    j.set("stage", str(p.stage));
    j.set("label", str(p.label));
    j.set("note", str(p.note));
    j.set("done", num(static_cast<double>(p.done)));
    j.set("total", num(static_cast<double>(p.total)));
    j.set("ok", boolean(p.ok));
    return j;
}

static core::ProgressFn dlProgress() {
    return [](const core::DownloadProgress& p) { emit(progressJson(p)); };
}

static void fillDownloadResult(JValue& res, const core::DownloadResult& r) {
    res.set("downloaded", num(static_cast<double>(r.downloaded)));
    res.set("cached", num(static_cast<double>(r.cached)));
    res.set("failed", num(static_cast<double>(r.failed)));
    res.set("checked", num(static_cast<double>(r.checked)));
    res.set("bad", num(static_cast<double>(r.bad)));
}

// ------------------------------------------------------------------ 命令 ----
static int cmdState(const Ctx& c, const Args& a) {
    const std::vector<core::JavaInfo> javas = core::findJava(c.layout, c.cfg);
    JValue res = okResult();
    res.set("layout", layoutJson(c));
    res.set("config", configJson(c.cfg));
    JValue ja = JValue::arrayV();
    for (const auto& j : javas) ja.push(javaJson(j));
    res.set("javas", std::move(ja));
    res.set("versions", localVersions(c));
    res.set("resources", [&] {
        JValue groups = obj();
        const fs::path iso = core::isolatedGameDir(c.layout, c.cfg);
        for (const char* sub : {"saves", "resourcepacks", "shaderpacks", "mods"}) {
            JValue arr = JValue::arrayV();
            for (const auto& e : core::listEntries(iso / sub)) arr.push(entryJson(e, sub));
            groups.set(sub, std::move(arr));
        }
        return groups;
    }());
    res.set("requiredJava", num(core::requiredJavaMajor(c.layout, c.cfg.version)));
    res.set("memoryMb", num(core::systemMemoryMb()));
    res.set("diskMb", num(static_cast<double>(core::freeDiskMb(c.layout.appDir))));
    res.set("wayland", boolean(!mc264::fsx::env("WAYLAND_DISPLAY").empty() &&
                              mc264::fsx::env("XDG_SESSION_TYPE") == "wayland"));
    res.set("niri", boolean(core::isNiriSession()));
    res.set("arch", str(core::detectArch()));
    res.set("mirror", str(c.cfg.mirror));
    (void)a;
    emit(res);
    return 0;
}

static int cmdConfig(Ctx& c, const Args& a) {
    if (a.pos.empty()) return failResult("用法: config <JSON 补丁>");
    if (int rc = applyPatch(c, a.pos[0]); rc) return rc;
    // 换了游戏目录：重新解析布局（守卫不过时 applyPatch 之后的布局仍用旧的）
    if (!c.cfg.gameDir.empty()) {
        core::Layout cand = core::Layout::at(c.root, c.cfg.gameDir);
        if (cand.writable()) c.layout = cand;
    }
    JValue res = okResult();
    res.set("config", configJson(c.cfg));
    res.set("layout", layoutJson(c));
    emit(res);
    return 0;
}

static int cmdOnline(const Ctx& c, const Args& a) {
    const bool snapshots = a.has("snapshots");
    const std::size_t limit = static_cast<std::size_t>(std::max(1, std::atoi(a.get("limit", "60").c_str())));
    auto list = core::onlineVersions(c.cfg.mirror, c.layout.configDir / "cache", snapshots, limit);
    if (!list) return failResult(list.error());
    JValue res = okResult();
    res.set("versions", strArray(*list));
    emit(res);
    return 0;
}

static int cmdLoaderVersions(const Ctx& c, const Args& a) {
    const std::string loader = a.pos.empty() ? "fabric" : a.pos[0];
    const std::string game = core::baseGameVersion(c.cfg.version);
    JValue arr = JValue::arrayV();
    if (loader == "neoforge") {
        auto list = core::neoForgeVersions(game, c.cfg.mirror, c.layout.configDir / "cache");
        if (!list) return failResult(list.error());
        for (const auto& v : *list) {
            JValue o = obj();
            o.set("version", str(v));
            // NeoForge 的清单没有稳定标记，-alpha / -beta 视为预览版
            o.set("stable", boolean(v.find("-alpha") == std::string::npos &&
                                   v.find("-beta") == std::string::npos));
            arr.push(std::move(o));
        }
    } else {
        auto list = core::loaderVersions(loader, c.layout.configDir / "cache");
        if (!list) return failResult(list.error());
        for (const auto& x : *list) {
            JValue o = obj();
            o.set("version", str(x.version));
            o.set("stable", boolean(x.stable));
            arr.push(std::move(o));
        }
    }
    JValue res = okResult();
    res.set("versions", std::move(arr));
    res.set("game", str(game));
    res.set("installed", str(core::installedLoaderVersion(c.layout, game, loader)));
    emit(res);
    return 0;
}

static int cmdInstall(Ctx& c, const Args& a) {
    if (a.pos.empty())
        return failResult("用法: install <版本> [--loader fabric|quilt|neoforge] [--loader-version X] [--verify]");
    const std::string version = a.pos[0];
    const std::string loader = a.get("loader");
    const std::string loaderVer = a.get("loader-version");
    core::DownloadOptions opt;
    if (a.has("verify")) opt.mode = core::DownloadMode::Verify;

    // 先按原版装（加载器 json 要以原版 json 为基底），再叠加加载器
    c.cfg.version = version;
    c.cfg.profile.clear();
    c.cfg.fabric = false;
    if (auto r = c.cfg.save(c.layout.configFile); !r) return failResult("保存配置失败: " + r.error());

    core::DownloadResult r = core::downloadAll(c.layout, c.cfg, dlProgress(), opt, g_stop.get_token());
    auto failDownload = [&](const char* what) {
        JValue e = obj();
        e.set("cancelled", boolean(r.cancelled));
        e.set("stage", str("download"));
        return failResult(r.cancelled ? "已取消" : (r.error.empty() ? what : r.error), e);
    };
    if (!r.ok) return failDownload("下载未完成");

    if (!loader.empty()) {
        const fs::path cache = c.layout.configDir / "cache";
        auto note = [](const std::string& n) {
            core::DownloadProgress p;
            p.stage = "loader";
            p.label = n;
            p.ok = true;
            emit(progressJson(p));
        };
        if (loader == "neoforge") {
            // NeoForge 的版本号自己一套（26.3.0.x），清单按 MC 版本前缀过滤
            std::string lv = loaderVer;
            if (lv.empty()) {
                auto list = core::neoForgeVersions(core::baseGameVersion(version), c.cfg.mirror, cache);
                if (!list) return failResult("获取 NeoForge 版本失败: " + list.error());
                lv = list->front();
            }
            auto st = core::installNeoForge(c.layout, c.cfg, core::baseGameVersion(version), lv, note);
            if (!st) return failResult("安装 NeoForge 失败: " + st.error());
        } else {
            std::string lv = loaderVer;
            if (lv.empty()) {
                auto list = core::loaderVersions(loader, cache);
                if (!list) return failResult("获取加载器版本失败: " + list.error());
                for (const auto& x : *list)
                    if (x.stable) { lv = x.version; break; }
                if (lv.empty() && !list->empty()) lv = list->front().version;
            }
            auto st = core::installLoader(c.layout, c.cfg, loader, lv, note);
            if (!st) return failResult("安装加载器失败: " + st.error());
        }
        if (auto s = c.cfg.save(c.layout.configFile); !s) return failResult("保存配置失败: " + s.error());
        r = core::downloadAll(c.layout, c.cfg, dlProgress(), opt, g_stop.get_token());
        if (!r.ok) return failDownload("加载器依赖下载未完成");
    }

    JValue res = okResult();
    res.set("version", str(core::versionDirName(c.cfg)));
    fillDownloadResult(res, r);
    res.set("config", configJson(c.cfg));
    emit(res);
    return 0;
}

static int cmdPrepareLaunch(Ctx& c, const Args& a) {
    if (int rc = applyPatch(c, a.pos.empty() ? "" : a.pos[0]); rc) return rc;
    const std::string optId = core::versionDirName(c.cfg);
    core::VersionOptions vopt = c.cfg.optionsFor(optId);
    core::Config run = c.cfg;
    run.extraJvmArgs = vopt.extraJvmArgs;
    run.language = vopt.language;
    run.gameDisplay = vopt.gameDisplay;
    run.appliedLanguage = vopt.appliedLanguage;

    JValue notices = JValue::arrayV();
    // 游戏以 options.txt 的 lang: 为准（--language 只是初始默认），设置变了就写进去；没变就不动
    const std::string wantLang = core::effectiveGameLanguage(run);
    if (wantLang != run.appliedLanguage) {
        const auto langRes = core::applyGameLanguage(
            core::isolatedGameDir(c.layout, run), wantLang);
        if (langRes) {
            vopt.appliedLanguage = wantLang;
            c.cfg.versionOptions[optId] = vopt;
            (void)c.cfg.save(c.layout.configFile);
            notices.push(str("游戏语言 → " + wantLang));
        } else {
            notices.push(str("写 options.txt 语言失败: " + langRes.error()));
        }
    }

    const std::vector<core::JavaInfo> javas = core::findJava(c.layout, c.cfg);
    const int required = core::requiredJavaMajor(c.layout, c.cfg.version);
    core::JavaInfo java;
    if (!c.cfg.javaPath.empty()) {
        java.path = c.cfg.javaPath;
        java.valid = mc264::fsx::isFile(java.path);
        java.major = required;  // 手动指定：信任用户
        java.version = "手动指定";
    } else {
        for (const auto& j : javas)
            if (j.valid) { java = j; break; }
    }
    if (!java.valid || java.major < required) {
        int best = 0;
        for (const auto& j : javas)
            if (j.valid) best = std::max(best, j.major);
        JValue e = obj();
        e.set("need", num(required));
        e.set("have", num(java.valid ? java.major : best));
        e.set("gate", boolean(true));
        return failResult("Java 不达标：需要 >= " + std::to_string(required) + "，当前 " +
                          std::to_string(java.valid ? java.major : best), e);
    }
    if (core::effectiveVersionId(c.layout, run) != optId)
        notices.push(str("找不到 " + optId + "，本次改用原版 " + core::effectiveVersionId(c.layout, run) + " 启动"));

    core::LaunchPlan plan = core::buildLaunchPlan(c.layout, run, java);
    if (!plan.ok()) return failResult("无法启动: " + plan.error);
    fs::path logPath;
    if (auto lp = core::newLogPath(c.layout.gameDir / "note", core::effectiveVersionId(c.layout, c.cfg)))
        logPath = *lp;

    JValue res = okResult();
    res.set("argv", strArray(plan.argv));
    res.set("workDir", str(pathText(plan.workDir)));
    res.set("logPath", str(pathText(logPath)));
    res.set("java", javaJson(java));
    res.set("mainClass", str(plan.mainClass));
    res.set("gameDisplay", str(run.gameDisplay));
    res.set("notices", std::move(notices));
    res.set("config", configJson(c.cfg));
    emit(res);
    return 0;
}

static int cmdFinishLaunch(const Ctx& c, const Args& a) {
    const fs::path logPath = a.pos.empty() ? fs::path{} : mc264::fsx::fromUtf8(a.pos[0]);
    const int code = a.pos.size() < 2 ? 0 : std::atoi(a.pos[1].c_str());
    const int removed = core::pruneLogs(c.layout.gameDir / "note", 10);
    JValue res = okResult();
    res.set("removed", num(removed));
    if (code != 0) {
        auto report = core::collectCrashReport(c.layout, core::effectiveVersionId(c.layout, c.cfg), logPath, code);
        if (report) {
            res.set("report", str(report->string()));
            if (auto text = mc264::fsx::readText(*report)) {
                std::string t = std::move(*text);
                if (t.size() > 12000) t.resize(12000);
                res.set("reportText", str(std::move(t)));
            }
        } else {
            res.set("reportError", str(report.error()));
        }
    }
    emit(res);
    return 0;
}

static int cmdCheck(const Ctx& c, const Args& a) {
    const auto items = core::compatibility(c.layout, c.cfg, core::findJava(c.layout, c.cfg), a.has("network"));
    JValue arr = JValue::arrayV();
    for (const auto& it : items) {
        JValue o = obj();
        o.set("name", str(it.name));
        o.set("ok", boolean(it.ok));
        o.set("detail", str(it.detail));
        arr.push(std::move(o));
    }
    JValue res = okResult();
    res.set("items", std::move(arr));
    emit(res);
    return 0;
}

static int cmdDirs(const Ctx& c) {
    JValue arr = JValue::arrayV();
    for (const auto& d : core::scanGameDirs(c.layout, c.cfg.gameDir)) {
        JValue o = obj();
        o.set("path", str(pathText(d.path)));
        o.set("versions", num(d.versions));
        o.set("mods", num(d.mods));
        o.set("current", boolean(d.current));
        o.set("exists", boolean(d.exists));
        o.set("size", num(d.exists ? static_cast<double>(mc264::fsx::dirSize(d.path)) : 0.0));
        arr.push(std::move(o));
    }
    JValue res = okResult();
    res.set("dirs", std::move(arr));
    emit(res);
    return 0;
}

static int cmdEntries(const Ctx&, const Args& a) {
    if (a.pos.empty()) return failResult("用法: entries <目录>");
    JValue arr = JValue::arrayV();
    for (const auto& e : core::listEntries(mc264::fsx::fromUtf8(a.pos[0]))) arr.push(entryJson(e, ""));
    JValue res = okResult();
    res.set("entries", std::move(arr));
    emit(res);
    return 0;
}

static int cmdToggle(const Args& a) {
    if (a.pos.empty()) return failResult("用法: toggle <路径> [on|off]");
    const fs::path p(a.pos[0]);
    bool enabled = true;
    for (const auto& e : core::listEntries(p.parent_path()))
        if (e.path == p || pathText(e.path) + ".disabled" == pathText(p)) { enabled = e.enabled; break; }
    const bool want = a.pos.size() > 1 ? a.pos[1] == "on" : !enabled;
    if (auto r = core::setEntryEnabled(p, want); !r) return failResult(r.error());
    JValue res = okResult();
    res.set("enabled", boolean(want));
    emit(res);
    return 0;
}

static int cmdTrashMove(const Ctx& c, const Args& a) {
    if (a.pos.empty()) return failResult("用法: trash <路径>");
    auto r = core::moveToTrash(mc264::fsx::fromUtf8(a.pos[0]), core::trashRoot(c.layout));
    if (!r) return failResult(r.error());
    JValue res = okResult();
    res.set("dir", str(r->string()));
    emit(res);
    return 0;
}

static int cmdTrashList(const Ctx& c) {
    JValue arr = JValue::arrayV();
    uint64_t total = 0;
    for (const auto& t : core::listTrash(core::trashRoot(c.layout))) {
        JValue o = obj();
        o.set("when", str(t.when));
        o.set("name", str(t.name));
        o.set("original", str(pathText(t.original)));
        o.set("isDir", boolean(t.isDir));
        o.set("size", num(static_cast<double>(t.size)));
        arr.push(std::move(o));
        total += t.size;
    }
    JValue res = okResult();
    res.set("items", std::move(arr));
    res.set("total", num(static_cast<double>(total)));
    emit(res);
    return 0;
}

static int cmdTrashRestore(const Ctx& c, const Args& a) {
    if (a.pos.empty()) return failResult("用法: restore <时间戳>");
    for (const auto& t : core::listTrash(core::trashRoot(c.layout)))
        if (t.when == a.pos[0]) {
            if (auto r = core::restoreTrash(t); !r) return failResult(r.error());
            JValue res = okResult();
            res.set("restored", str(pathText(t.original)));
            emit(res);
            return 0;
        }
    return failResult("回收站里没有这一项");
}

static int cmdTrashEmpty(const Ctx& c) {
    uint64_t freed = 0;
    core::emptyTrash(core::trashRoot(c.layout), freed);
    JValue res = okResult();
    res.set("freed", num(static_cast<double>(freed)));
    emit(res);
    return 0;
}

static int cmdDeleteVersion(Ctx& c, const Args& a) {
    if (a.pos.empty()) return failResult("用法: delete-version <id>");
    const fs::path dir = c.layout.versionDir(a.pos[0]);
    if (!mc264::fsx::isDir(dir)) return failResult("没有这个版本目录: " + pathText(dir));
    auto r = core::moveToTrash(dir, core::trashRoot(c.layout));
    if (!r) return failResult(r.error());
    if (a.pos[0] == core::effectiveVersionId(c.layout, c.cfg)) {
        // 删的是当前版本：退回同底版本的原版（如果有），否则留在原处由界面提示重下
        const std::string base = core::baseGameVersion(a.pos[0]);
        if (mc264::fsx::isFile(c.layout.versionJson(base))) {
            c.cfg.version = base;
            c.cfg.profile.clear();
            c.cfg.fabric = false;
            (void)c.cfg.save(c.layout.configFile);
        }
    }
    JValue res = okResult();
    res.set("config", configJson(c.cfg));
    emit(res);
    return 0;
}

// --------------------------------------------------------------- Modrinth ----
static std::string modLoader(const Ctx& c) {
    if (auto pi = core::prismInstance(c.cfg.version); pi && !pi->loader.empty()) return pi->loader;
    if (!c.cfg.profile.empty()) return c.cfg.profile;
    return "fabric";
}
static const char* resourceDirFor(const std::string& type) {
    if (type == "resourcepack") return "resourcepacks";
    if (type == "shader") return "shaderpacks";
    return "mods";
}

static int cmdModSearch(const Ctx& c, const Args& a) {
    const std::string type = a.get("type", "mod");
    const std::string loader = type == "mod" ? modLoader(c) : "";
    const std::string game = core::baseGameVersion(c.cfg.version);
    auto hits = mr::search(a.get("q"), loader, game, a.get("sort", "relevance"), c.layout.configDir / "cache", type);
    if (!hits) return failResult("搜索失败: " + hits.error());
    JValue arr = JValue::arrayV();
    for (const auto& h : *hits) {
        JValue o = obj();
        o.set("id", str(h.id));
        o.set("title", str(h.title));
        o.set("author", str(h.author));
        o.set("description", str(h.description));
        o.set("downloads", num(static_cast<double>(h.downloads)));
        arr.push(std::move(o));
    }
    JValue res = okResult();
    res.set("hits", std::move(arr));
    res.set("loader", str(loader));
    res.set("game", str(game));
    emit(res);
    return 0;
}

static JValue mrVersionJson(const mr::Version& v) {
    JValue o = obj();
    o.set("id", str(v.id));
    o.set("projectId", str(v.projectId));
    o.set("name", str(v.name));
    o.set("number", str(v.number));
    o.set("versionType", str(v.versionType));
    o.set("gameVersions", strArray(v.gameVersions));
    o.set("loaders", strArray(v.loaders));
    const mr::File* f = mr::primaryFile(v);
    JValue file = obj();
    if (f) {
        file.set("url", str(f->url));
        file.set("filename", str(f->filename));
        file.set("sha1", str(f->sha1));
        file.set("size", num(static_cast<double>(f->size)));
    }
    o.set("file", std::move(file));
    return o;
}

static int cmdModVersions(const Ctx& c, const Args& a) {
    if (a.pos.empty()) return failResult("用法: mods versions <项目 id> [--type]");
    const std::string type = a.get("type", "mod");
    const std::string loader = type == "mod" ? modLoader(c) : "";
    const std::string game = core::baseGameVersion(c.cfg.version);
    auto list = mr::versions(a.pos[0], loader, game, c.layout.configDir / "cache");
    if (!list) return failResult("获取版本列表失败: " + list.error());
    JValue arr = JValue::arrayV();
    for (const auto& v : *list) arr.push(mrVersionJson(v));
    JValue res = okResult();
    res.set("versions", std::move(arr));
    emit(res);
    return 0;
}

static int cmdModInstall(const Ctx& c, const Args& a) {
    if (a.pos.empty())
        return failResult("用法: mods install <项目 id> --type mod|resourcepack|shader [--version-id X]");
    const std::string type = a.get("type", "mod");
    const std::string loader = type == "mod" ? modLoader(c) : "";
    const std::string game = core::baseGameVersion(c.cfg.version);
    const fs::path cache = c.layout.configDir / "cache";

    mr::Version version;
    if (a.has("version-id")) {
        auto byId = mr::versionById(a.get("version-id"), cache);
        if (!byId) return failResult("找不到这个版本: " + byId.error());
        version = std::move(*byId);
    } else {
        auto list = mr::versions(a.pos[0], loader, game, cache);
        if (!list) return failResult("获取版本列表失败: " + list.error());
        if (list->empty()) return failResult("没有适配 " + game + " 的版本");
        version = list->front();
    }
    mr::DepPlan plan;
    if (type == "mod") {
        auto p = mr::resolveDependencies(version, loader, game, cache);
        if (!p) return failResult("解析前置失败: " + p.error());
        plan = std::move(*p);
    }
    const fs::path destDir = core::isolatedGameDir(c.layout, c.cfg) / resourceDirFor(type);
    if (auto r = mc264::fsx::makeDirs(destDir); !r) return failResult(r.error());

    JValue resolved = JValue::arrayV();
    JValue manual = JValue::arrayV();
    JValue cached = JValue::arrayV();
    std::vector<mc264::dl::Task> tasks;
    auto addFile = [&](const std::string& title, const mr::File& f) {
        if (f.url.empty() || f.filename.empty()) return;
        const fs::path dest = destDir / f.filename;
        if (mc264::fsx::isFile(dest) && mc264::dl::sha1Matches(dest, f.sha1).value_or(false)) {
            cached.push(str(f.filename));
            return;
        }
        JValue o = obj();
        o.set("title", str(title));
        o.set("file", str(f.filename));
        o.set("size", num(static_cast<double>(f.size)));
        resolved.push(std::move(o));
        tasks.push_back(mc264::dl::Task{f.url, dest, f.sha1, 0644, title + " (" + f.filename + ")"});
    };
    const mr::File* rootFile = mr::primaryFile(version);
    if (!rootFile) return failResult("这个版本没有可下载的主文件");
    addFile(version.name.empty() ? a.pos[0] : version.name, *rootFile);
    for (const auto& d : plan.resolved) addFile(d.title, d.file);
    for (const auto& d : plan.manual) {
        JValue o = obj();
        o.set("title", str(d.title));
        o.set("reason", str(d.reason));
        o.set("url", str(d.url));
        manual.push(std::move(o));
    }
    JValue planJson = obj();
    planJson.set("event", str("plan"));
    planJson.set("resolved", std::move(resolved));
    planJson.set("manual", manual);
    planJson.set("destDir", str(pathText(destDir)));
    emit(planJson);

    const auto run = mc264::dl::runTasks(
        tasks, "", static_cast<std::size_t>(std::clamp(c.cfg.jobs, 1, 16)), 180, true,
        [](const mc264::dl::TaskProgress& p) {
            JValue j = obj();
            j.set("event", str("progress"));
            j.set("stage", str("mod"));
            j.set("label", str(p.label));
            j.set("note", str(p.note));
            j.set("done", num(static_cast<double>(p.done)));
            j.set("total", num(static_cast<double>(p.total)));
            j.set("ok", boolean(p.ok));
            emit(j);
        },
        g_stop.get_token());

    JValue res = obj();
    res.set("ok", boolean(run.failed == 0 && !run.cancelled));
    if (run.cancelled) res.set("error", str("已取消"));
    else if (run.failed) res.set("error", str("有 " + std::to_string(run.failed) + " 个文件下载失败"));
    res.set("cancelled", boolean(run.cancelled));
    res.set("installed", strArray([&] {
        std::vector<std::string> v;
        for (const auto& t : tasks) v.push_back(pathText(t.dest.filename()));
        return v;
    }()));
    res.set("cached", std::move(cached));
    res.set("failures", strArray(run.failures));
    res.set("manual", manual);
    res.set("destDir", str(pathText(destDir)));
    emit(res);
    return run.failed == 0 && !run.cancelled ? 0 : 1;
}

// ------------------------------------------------------------------- 入口 ----
static int coreMain(int argc, char** argv) {
    ::signal(SIGINT, onCancelSignal);
    ::signal(SIGTERM, onCancelSignal);
#ifndef _WIN32
    ::signal(SIGPIPE, SIG_IGN);
#endif

    std::string root;
    std::vector<std::string> rest;
    for (int i = 1; i < argc; ++i) {
        const std::string s = argv[i];
        if (s == "--root" && i + 1 < argc) root = argv[++i];
        else if (s.starts_with("--root=")) root = s.substr(7);
        else rest.push_back(s);
    }
    // parseArgs 要 char**：把去掉 --root 的参数重排成独立缓冲
    std::vector<std::string> storage = rest;
    std::vector<char*> av;
    av.reserve(storage.size() + 1);
    for (auto& s : storage) av.push_back(s.data());
    av.push_back(nullptr);
    if (rest.empty() || rest[0] == "help" || rest[0] == "--help") {
        std::fputs(
            "用法: mc264-core [--root <目录>] <命令> [参数]\n"
            "命令: state | config <patch> | online | loader-versions <fabric|quilt>\n"
            "      install <版本> [--loader fabric|quilt|neoforge] [--loader-version V] [--verify]\n"
            "      prepare-launch [patch] | finish-launch <日志> <退出码> | check [--network]\n"
            "      dirs | entries <目录> | toggle <路径> [on|off]\n"
            "      trash <路径> | trash-list | restore <时间戳> | empty-trash | delete-version <id>\n"
            "      mods search --q <词> --type mod|resourcepack|shader\n"
            "      mods versions <项目> [--type] | mods install <项目> [--type] [--version-id X]\n"
            "输出：每行一个 JSON；长任务先出 progress 行，最后一行带 ok 字段\n",
            stderr);
        return rest.empty() ? 1 : 0;
    }
    const std::string cmd = rest[0];
    Args a = parseArgs(static_cast<int>(rest.size()), av.data(), 1);

    Ctx c;
    if (int rc = initCtx(c, root); rc) return rc;

    try {
        if (cmd == "state") return cmdState(c, a);
        if (cmd == "config") return cmdConfig(c, a);
        if (cmd == "online") return cmdOnline(c, a);
        if (cmd == "loader-versions") return cmdLoaderVersions(c, a);
        if (cmd == "install") return cmdInstall(c, a);
        if (cmd == "prepare-launch") return cmdPrepareLaunch(c, a);
        if (cmd == "finish-launch") return cmdFinishLaunch(c, a);
        if (cmd == "check") return cmdCheck(c, a);
        if (cmd == "dirs") return cmdDirs(c);
        if (cmd == "entries") return cmdEntries(c, a);
        if (cmd == "toggle") return cmdToggle(a);
        if (cmd == "trash") return cmdTrashMove(c, a);
        if (cmd == "trash-list") return cmdTrashList(c);
        if (cmd == "restore") return cmdTrashRestore(c, a);
        if (cmd == "empty-trash") return cmdTrashEmpty(c);
        if (cmd == "delete-version") return cmdDeleteVersion(c, a);
        if (cmd == "mods") {
            const std::string sub = a.pos.empty() ? "" : a.pos[0];
            Args sub2 = a;
            if (!sub2.pos.empty()) sub2.pos.erase(sub2.pos.begin());
            if (sub == "search") return cmdModSearch(c, sub2);
            if (sub == "versions") return cmdModVersions(c, sub2);
            if (sub == "install") return cmdModInstall(c, sub2);
            return failResult("用法: mods search|versions|install ...");
        }
    } catch (const std::exception& e) {
        return failResult(std::string("内部错误: ") + e.what());
    }
    return failResult("未知命令: " + cmd);
}

#ifdef _WIN32
// MSVC 的 main(char**) 使用当前 ANSI 代码页；wmain 转成 UTF-8，中文路径才可全程使用。
int wmain(int argc, wchar_t** argv) {
    SetConsoleOutputCP(CP_UTF8);
    std::vector<std::string> utf8;
    std::vector<char*> args;
    utf8.reserve(argc);
    args.reserve(argc + 1);
    for (int i = 0; i < argc; ++i) utf8.push_back(mc264::proc::narrow(argv[i]));
    for (auto& arg : utf8) args.push_back(arg.data());
    args.push_back(nullptr);
    return coreMain(argc, args.data());
}
#else
int main(int argc, char** argv) { return coreMain(argc, argv); }
#endif
