// launcher_core.hpp -- HMCL 式启动器的纯 C++23 核心（不依赖 Qt，可独立单测）
//
// 目录形态：[appDir/mc263-qt ELF][appDir/minecraft/ 游戏目录][appDir/.mc263/ 配置]
// 职责：路径布局与守卫、配置读写、Java 探测、兼容性查验、启动命令拼装、下载命令拼装。
// Qt 界面只负责展示与后台执行，全部逻辑在这里，便于离线测试。
#pragma once

#include "download.hpp"
#include "fs_util.hpp"
#include "mini_json.hpp"
#include "mini_zip.hpp"
#include "safe_path.hpp"

#include <algorithm>
#include <atomic>
#include <functional>
#include <set>
#include <map>
#include <sstream>
#include <cctype>
#include <cerrno>
#include <cstdint>
#include <ctime>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <string>
#include <sys/statvfs.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace mc263::core {

namespace fs = std::filesystem;
namespace fsx = mc263::fsx;
using mc263::JValue;

inline std::string detectArch() {
    struct utsname u{};
    if (uname(&u) == 0 && (std::string(u.machine) == "aarch64" || std::string(u.machine) == "arm64"))
        return "aarch64";
    return "x86_64";
}
inline std::string toLower(std::string s) {
    for (char& c : s) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return s;
}
inline uint64_t freeDiskMb(const fs::path& p) {
    struct statvfs v{};
    if (statvfs(p.c_str(), &v) != 0) return 0;
    return static_cast<uint64_t>(v.f_bavail) * v.f_frsize / (1024 * 1024);
}

// ------------------------------------------------------------ 内存实况 ----
// /proc/meminfo 的几个口径（和 free / 系统监视器一致）：
//   程序占用 = MemTotal - MemAvailable（含内核、页表等不可回收部分）
//   缓存     = Cached + SReclaimable - Shmem（可回收，紧张时会被自动释放）
//   仅可用   = MemAvailable（应用真正能拿到的量，已把缓存的可回收部分算进去）
struct MemInfo {
    uint64_t totalMb = 0;      // 物理内存总量
    uint64_t freeMb = 0;       // MemFree：完全空闲
    uint64_t availableMb = 0;  // MemAvailable：可用（含可回收缓存）
    uint64_t buffersMb = 0;    // Buffers
    uint64_t cachedMb = 0;     // 文件页缓存（可回收）
    uint64_t usedMb = 0;       // 其他程序实际占用 = total - available
};

inline MemInfo parseMemInfo(const std::string& text) {
    MemInfo m;
    uint64_t freeMb = 0, availMb = 0, buffersMb = 0, cachedMb = 0, sreclaimMb = 0, shmemMb = 0;
    std::istringstream in(text);
    std::string key, rest;
    uint64_t value = 0;
    while (in >> key >> value) {
        std::getline(in, rest);  // 吃掉行尾的 " kB" / 注释
        if (key == "MemTotal:") m.totalMb = value / 1024;
        else if (key == "MemFree:") freeMb = value / 1024;
        else if (key == "MemAvailable:") availMb = value / 1024;
        else if (key == "Buffers:") buffersMb = value / 1024;
        else if (key == "Cached:") cachedMb = value / 1024;
        else if (key == "SReclaimable:") sreclaimMb = value / 1024;
        else if (key == "Shmem:") shmemMb = value / 1024;
    }
    uint64_t cache = cachedMb + sreclaimMb;
    cache = cache > shmemMb ? cache - shmemMb : cachedMb;
    m.freeMb = freeMb;
    m.buffersMb = buffersMb;
    m.cachedMb = cache;
    // 老内核（< 3.14）没有 MemAvailable，用 free + cache 估算
    if (availMb == 0) availMb = freeMb + cache;
    if (m.totalMb > 0 && availMb > m.totalMb) availMb = m.totalMb;
    m.availableMb = availMb;
    m.usedMb = m.totalMb > availMb ? m.totalMb - availMb : 0;
    return m;
}

inline MemInfo readMemInfo() {
    std::ifstream in("/proc/meminfo");
    std::stringstream ss;
    ss << in.rdbuf();
    return parseMemInfo(ss.str());
}

inline int systemMemoryMb() {
    auto m = readMemInfo();
    return static_cast<int>(m.totalMb);
}

// ------------------------------------------------- 显示后端（Qt 平台插件）----
// Linux 桌面已普遍只提供 Wayland 会话（KDE Plasma 6 默认如此，XWayland 可能完全缺席）。
// 创建 QApplication 之前在这里决定 QT_QPA_PLATFORM：
//   1. 用户已设置（或命令行 -platform）→ 一律尊重，不干预；
//   2. Wayland 会话且装了 wayland 插件 → wayland（原生，无 XWayland 转发）；
//   3. Wayland 会话但只有 xcb → 回退 xcb（XWayland），并提示补装插件；
//   4. 两个插件都没有 → 直接给出可读错误，避免 Qt 自己 qFatal 出一堆看不懂的日志。
struct PlatformPick {
    std::string plugin;  // 要写入 QT_QPA_PLATFORM 的值；空 = 不干预 / 不可用
    std::string note;    // 面向用户的一句话说明
    bool fatal = false;  // true = 没有任何可用后端
};

inline PlatformPick choosePlatform(const std::string& forced, bool waylandSession,
                                   bool hasWayland, bool hasXcb) {
    if (!forced.empty()) return {forced, "沿用已设置的 QT_QPA_PLATFORM=" + forced, false};
    if (waylandSession) {
        if (hasWayland) return {"wayland", "Wayland 会话 → 原生 wayland 后端", false};
        if (hasXcb) return {"xcb", "Wayland 会话缺少 qt6-qtwayland → 经 XWayland 回退 xcb", false};
        return {"", "Wayland 会话下找不到 wayland / xcb 平台插件：请安装 qt6-qtwayland"
                    "（Fedora）或 libQt6WaylandClient6（openSUSE）", true};
    }
    if (hasXcb) return {"xcb", "X11 会话 → xcb 后端", false};
    if (hasWayland) return {"wayland", "没有 X11 显示，改用 wayland 后端", false};
    return {"", "找不到可用的 Qt 平台插件（wayland / xcb 均缺失）", true};
}

// ------------------------------------------------------------------ 布局 ----
struct Layout {
    fs::path appDir;        // ELF 所在目录
    fs::path gameDir;       // 游戏目录（默认 appDir/minecraft）
    fs::path configDir;     // appDir/.mc263
    fs::path configFile;    // configDir/config.json
    fs::path versionsDir, librariesDir, assetsDir, runtimeDir, modsDir, nativesDir;
    mc263::safe::Policy policy;

    static Layout at(const fs::path& root, const std::string& gameDirOverride = "") {
        Layout l;
        l.appDir = root;
        // 应用目录本身就是可信沙箱根（用户要求游戏目录建在应用目录下）
        std::string envRoot = fsx::env("MC263_SANDBOX_ROOT");
        l.policy.sandboxRoot = envRoot.empty() ? l.appDir : mc263::safe::normalize(fs::path(envRoot));
        l.policy.allowOutside = fsx::env("MC263_ALLOW_OUTSIDE") == "1";
        l.gameDir = gameDirOverride.empty()
                        ? l.appDir / "minecraft"
                        : mc263::safe::normalize(fs::path(gameDirOverride));
        // 用户在界面里自己选的游戏目录可能落在 ~ 下（沙箱根之外），显式选择就认它，
        // 但仍然拒绝 /etc、/usr 这类系统关键路径。
        if (!gameDirOverride.empty() && !mc263::safe::isCritical(l.gameDir))
            l.policy.extraRoots.push_back(l.gameDir);
        l.configDir = l.appDir / ".mc263";
        l.configFile = l.configDir / "config.json";
        l.versionsDir = l.gameDir / "versions";
        l.librariesDir = l.gameDir / "libraries";
        l.assetsDir = l.gameDir / "assets";
        l.runtimeDir = l.gameDir / "runtime";
        l.modsDir = l.gameDir / "mods";
        l.nativesDir = l.gameDir / "natives";
        return l;
    }
    // exe 所在目录通常就是应用目录；若那里不可写（例如装进 /usr/bin），
    // 调用方应改用 XDG 数据目录，用 at() 指定 root。
    static Layout detect(const fs::path& exe, const std::string& gameDirOverride = "") {
        return at(mc263::safe::normalize(exe).parent_path(), gameDirOverride);
    }
    [[nodiscard]] Status writable() const {
        for (const fs::path& p : {gameDir, configDir}) {
            if (auto r = mc263::safe::checkWrite(p, policy); !r) return fail(r.error());
        }
        return {};
    }
    [[nodiscard]] Status ensure() const {
        if (auto r = writable(); !r) return r;
        for (const fs::path& p : {gameDir, configDir, versionsDir, librariesDir,
                                  assetsDir / "indexes", assetsDir / "objects",
                                  runtimeDir, modsDir, nativesDir}) {
            if (auto r = fsx::makeDirs(p); !r) return r;
        }
        return {};
    }
    fs::path versionDir(const std::string& version) const { return versionsDir / version; }
    fs::path versionJson(const std::string& version) const {
        return versionsDir / version / (version + ".json");
    }
    fs::path versionJar(const std::string& version) const {
        return versionsDir / version / (version + ".jar");
    }
};

// ------------------------------------------------------------------ 配置 ----
struct VersionOptions {
    std::vector<std::string> extraJvmArgs;
    std::string language;
    std::string gameDisplay = "auto";
    std::string appliedLanguage;
};

struct Config {
    std::string version = "26.3";
    std::string username;
    std::string javaPath;
    std::string mirror = "official";
    std::string arch = detectArch();
    std::string gameDir;  // 空 = 用应用目录下的 minecraft/
    bool autoMemory = true;  // 默认交给 JVM 自己决定堆大小（不传 -Xmx/-Xms）
    int memoryMb = 4096;
    int minMemoryMb = 0;
    int jobs = 10;
    bool fabric = false;
    std::string profile;  // 加载器 profile 名（如 fabric），空 = 原版
    std::string language;  // 游戏语言（en_us / zh_cn…）；空 = 跟随系统
    // 上次由启动器写进 options.txt 的语言（用来判断设置有没有变；空 = 还没写过）
    std::string appliedLanguage;
    // 游戏窗口后端：auto = 让游戏（SDL）自己选；wayland = SDL_VIDEO_DRIVER=wayland；
    // x11 = SDL_VIDEO_DRIVER=x11（走 XWayland）。只影响游戏进程。
    std::string gameDisplay = "auto";
    // 配色来源：auto = 检测到 Noctalia 色板就用它，否则跟随系统；system = 只用系统调色板；
    // noctalia = 强制读 Noctalia 的 Material You 色板（读不到就退回系统）
    std::string themeSource = "auto";
    std::vector<std::string> extraJvmArgs;
    std::vector<std::string> components = {"jar", "libraries", "assets", "runtime"};
    // 按版本目录名隔离的 JVM / 显示设置；没有条目时回退到上面的全局值
    std::map<std::string, VersionOptions> versionOptions;

    VersionOptions optionsFor(const std::string& id) const {
        const auto it = versionOptions.find(id);
        if (it != versionOptions.end()) return it->second;
        VersionOptions o;
        o.extraJvmArgs = extraJvmArgs;
        o.language = language;
        o.gameDisplay = gameDisplay;
        o.appliedLanguage = appliedLanguage;
        return o;
    }

    JValue toJson() const {
        JValue j = JValue::objectV();
        j.set("version", JValue::stringV(version));
        j.set("username", JValue::stringV(username));
        j.set("javaPath", JValue::stringV(javaPath));
        j.set("mirror", JValue::stringV(mirror));
        j.set("arch", JValue::stringV(arch));
        j.set("gameDir", JValue::stringV(gameDir));
        j.set("autoMemory", JValue::booleanV(autoMemory));
        j.set("memoryMb", JValue::numberV(memoryMb));
        j.set("minMemoryMb", JValue::numberV(minMemoryMb));
        j.set("jobs", JValue::numberV(jobs));
        j.set("fabric", JValue::booleanV(fabric));
        j.set("profile", JValue::stringV(profile));
        j.set("language", JValue::stringV(language));
        j.set("appliedLanguage", JValue::stringV(appliedLanguage));
        j.set("gameDisplay", JValue::stringV(gameDisplay));
        j.set("themeSource", JValue::stringV(themeSource));
        JValue a = JValue::arrayV();
        for (const auto& s : extraJvmArgs) a.push(JValue::stringV(s));
        j.set("extraJvmArgs", a);
        JValue c = JValue::arrayV();
        for (const auto& s : components) c.push(JValue::stringV(s));
        j.set("components", c);
        JValue vo = JValue::objectV();
        for (const auto& [id, opt] : versionOptions) {
            JValue x = JValue::objectV();
            JValue args = JValue::arrayV();
            for (const auto& a : opt.extraJvmArgs) args.push(JValue::stringV(a));
            x.set("extraJvmArgs", args);
            x.set("language", JValue::stringV(opt.language));
            x.set("gameDisplay", JValue::stringV(opt.gameDisplay));
            x.set("appliedLanguage", JValue::stringV(opt.appliedLanguage));
            vo.set(id, x);
        }
        j.set("versionOptions", vo);
        return j;
    }
    static Config fromJson(const JValue& j) {
        Config c;
        auto s = [&](const char* k, std::string& out) {
            const JValue* v = j.find(k);
            if (v && v->isString()) out = v->str();
        };
        s("version", c.version); s("username", c.username); s("javaPath", c.javaPath);
        s("mirror", c.mirror); s("arch", c.arch); s("gameDir", c.gameDir);
        const JValue* am = j.find("autoMemory"); if (am) c.autoMemory = am->boolean(true);
        const JValue* m = j.find("memoryMb"); if (m) c.memoryMb = static_cast<int>(m->number(4096));
        const JValue* mi = j.find("minMemoryMb"); if (mi) c.minMemoryMb = static_cast<int>(mi->number(0));
        const JValue* jobs = j.find("jobs"); if (jobs) c.jobs = static_cast<int>(jobs->number(10));
        const JValue* f = j.find("fabric"); if (f) c.fabric = f->boolean(false);
        s("profile", c.profile); s("language", c.language);
        s("appliedLanguage", c.appliedLanguage); s("gameDisplay", c.gameDisplay);
        s("themeSource", c.themeSource);
        if (c.themeSource != "auto" && c.themeSource != "system" && c.themeSource != "noctalia")
            c.themeSource = "auto";
        if (c.gameDisplay != "auto" && c.gameDisplay != "wayland" && c.gameDisplay != "x11")
            c.gameDisplay = "auto";
        const JValue* a = j.find("extraJvmArgs");
        if (a && a->isArray()) { c.extraJvmArgs.clear(); for (const auto& v : a->array()) if (v.isString()) c.extraJvmArgs.push_back(v.str()); }
        const JValue* cc = j.find("components");
        if (cc && cc->isArray()) { c.components.clear(); for (const auto& v : cc->array()) if (v.isString()) c.components.push_back(v.str()); }
        const JValue* vo = j.find("versionOptions");
        if (vo && vo->isObject()) {
            for (const auto& [id, x] : vo->object()) {
                VersionOptions opt;
                if (const JValue* args = x.find("extraJvmArgs"); args && args->isArray())
                    for (const auto& v : args->array())
                        if (v.isString()) opt.extraJvmArgs.push_back(v.str());
                if (const JValue* lv = x.find("language"); lv && lv->isString()) opt.language = lv->str();
                if (const JValue* gv = x.find("gameDisplay"); gv && gv->isString())
                    opt.gameDisplay = gv->str();
                if (const JValue* av = x.find("appliedLanguage"); av && av->isString())
                    opt.appliedLanguage = av->str();
                if (opt.gameDisplay != "auto" && opt.gameDisplay != "wayland" &&
                    opt.gameDisplay != "x11")
                    opt.gameDisplay = "auto";
                c.versionOptions[id] = std::move(opt);
            }
        }
        if (c.version.empty()) c.version = "26.3";
        if (c.arch.empty()) c.arch = detectArch();
        if (c.memoryMb < 256) c.memoryMb = 256;
        return c;
    }
    [[nodiscard]] Status load(const fs::path& p) {
        auto text = fsx::readText(p);
        if (!text) return fail(text.error());
        auto j = mc263::parseJson(*text);
        if (!j) return fail(j.error());
        *this = fromJson(*j);
        return {};
    }
    [[nodiscard]] Status save(const fs::path& p) const {
        if (auto r = fsx::makeDirs(p.parent_path()); !r) return r;
        return fsx::writeText(p, mc263::jsonDump(toJson()));
    }
    std::string xmxString() const { return "-Xmx" + std::to_string(memoryMb) + "M"; }
    std::string xmsString() const { return minMemoryMb > 0 ? "-Xms" + std::to_string(minMemoryMb) + "M" : ""; }
};

// 版本目录名：装了加载器就是 <版本>+<profile>
inline std::string versionDirName(const Config& c) {
    // 下拉框可能直接给出完整目录名（26.3+fabric）；这种情况不要再拼一次后缀
    if (c.version.find('+') != std::string::npos) return c.version;
    if (!c.profile.empty()) return c.version + "+" + c.profile;
    return c.fabric ? c.version + "+fabric" : c.version;
}

// 实际该用的版本目录名：配置里可能还留着 profile（quilt/fabric），
// 但那个加载器版本已经被删/还没装 —— 这时退回原版版本，而不是报
// “缺少版本 json: …+quilt/…+quilt.json”（玩家删 versions/ 里的目录很正常）。
inline std::string effectiveVersionId(const Layout& l, const Config& c) {
    const std::string composed = versionDirName(c);
    if (composed == c.version) return composed;
    std::error_code ec;
    if (fs::is_regular_file(l.versionJson(composed), ec)) return composed;
    if (fs::is_regular_file(l.versionJson(c.version), ec)) return c.version;
    return composed;
}

// 版本隔离后的 gameDir：每个版本一个目录，存档 / mods / 资源包互不干扰
inline fs::path isolatedGameDir(const Layout& l, const Config& c) {
    return l.versionsDir / effectiveVersionId(l, c);
}

struct GameDirInfo {
    fs::path path;
    int versions = 0;      // versions/ 下带同名 json 的目录数
    int mods = 0;          // mods/*.jar 数量
    bool current = false;  // 是否是当前使用的目录
    bool exists = false;
};

// 扫一圈可能被当成游戏目录的位置（ELF 旁边的 minecraft/、rpm 装完的 XDG 目录、~/.minecraft 等）
// 只列真实存在的目录，避免列出「虚空目录」；当前生效目录例外——首次运行它可能还没建出来
inline std::vector<GameDirInfo> scanGameDirs(const Layout& l, const std::string& currentCfg) {
    auto existsDir = [](const fs::path& p) {
        std::error_code ec;
        return fs::is_directory(p, ec);
    };

    std::vector<fs::path> cands;
    if (!currentCfg.empty() && (existsDir(currentCfg) || currentCfg == l.gameDir.string()))
        cands.push_back(currentCfg);
    cands.push_back(l.gameDir);  // 永远保留：正在用的目录，哪怕还没创建
    const fs::path home = fsx::env("HOME").empty() ? fs::path(".") : fs::path(fsx::env("HOME"));
    if (existsDir(home / ".minecraft")) cands.push_back(home / ".minecraft");
    const std::string xdg = fsx::env("XDG_DATA_HOME");
    const fs::path xdgDir =
        (xdg.empty() ? home / ".local" / "share" : fs::path(xdg)) / "mc263" / "minecraft";
    if (existsDir(xdgDir)) cands.push_back(xdgDir);

    std::vector<fs::path> seen;
    std::vector<GameDirInfo> out;
    for (const auto& raw : cands) {
        std::error_code ec;
        fs::path p = fs::weakly_canonical(raw, ec);
        if (ec) p = raw;
        bool dup = false;
        for (const auto& s : seen) if (s == p) { dup = true; break; }
        if (dup) continue;
        seen.push_back(p);

        GameDirInfo info;
        info.path = p;
        info.exists = fsx::isDir(p);
        if (info.exists) {
            if (fsx::isDir(p / "versions")) {
                for (fs::directory_iterator it(p / "versions", ec), end; !ec && it != end; it.increment(ec)) {
                    if (!it->is_directory()) continue;
                    const std::string n = it->path().filename().string();
                    if (fsx::isFile(it->path() / (n + ".json"))) info.versions++;
                }
            }
            if (fsx::isDir(p / "mods")) {
                for (fs::directory_iterator it(p / "mods", ec), end; !ec && it != end; it.increment(ec)) {
                    if (it->is_regular_file() && it->path().extension() == ".jar") info.mods++;
                }
            }
        }
        out.push_back(std::move(info));
    }
    // 当前生效的目录打标记
    std::error_code ec;
    const fs::path cur = fs::weakly_canonical(l.gameDir, ec);
    for (auto& g : out) if (g.path == cur) g.current = true;
    return out;
}

// ------------------------------------------------------------ 游戏语言 ----
// 系统 locale → Minecraft 语言代码；识别不了就退回 en_us
inline std::string detectSystemLanguage() {
    static const char* vars[] = {"LC_ALL", "LC_MESSAGES", "LANG", "LANGUAGE"};
    std::string raw;
    for (const char* v : vars) {
        const std::string val = fsx::env(v);
        if (val.empty()) continue;
        // C/POSIX 是明确选择：更高优先级的变量已经把 locale 定死，
        // 不能继续降级去看 LANGUAGE（gettext 在 C locale 下同样忽略它）
        if (val == "C" || val == "POSIX") return "en_us";
        raw = val;
        break;
    }
    if (raw.empty()) return "en_us";

    const size_t colon = raw.find(':');          // LANGUAGE="zh_CN:en_US"
    if (colon != std::string::npos) raw = raw.substr(0, colon);
    const size_t dot = raw.find('.');            // zh_CN.UTF-8
    if (dot != std::string::npos) raw = raw.substr(0, dot);
    const size_t at = raw.find('@');             // sr_RS@latin
    if (at != std::string::npos) raw = raw.substr(0, at);

    std::string loc;
    for (char ch : raw) loc.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
    if (loc.empty()) return "en_us";

    static const char* known[] = {
        "en_us", "en_gb", "zh_cn", "zh_tw", "de_de", "es_es", "fr_fr", "it_it", "ja_jp", "ko_kr",
        "pt_br", "pt_pt", "ru_ru", "nl_nl", "pl_pl", "sv_se", "tr_tr", "da_dk", "fi_fi", "nb_no",
        "nn_no", "cs_cz", "hu_hu", "el_gr", "he_il", "uk_ua", "ro_ro", "bg_bg", "sk_sk", "sl_si",
        "hr_hr", "sr_rs", "lt_lt", "lv_lv", "et_ee", "ca_es", "eu_eu", "gl_es", "id_id", "ms_my",
        "th_th", "vi_vn", "ar_sa", "fa_ir", "hi_in", "bn_bd", "ta_in", "ur_pk", "be_by", "ka_ge",
        "az_az", "mk_mk", "sq_al", "bs_ba"};
    for (const char* k : known)
        if (loc == k) return loc;

    // 只有语言没有地区时的常见映射
    const std::string lang = loc.substr(0, loc.find('_'));
    static const std::pair<const char*, const char*> alias[] = {
        {"zh", "zh_cn"},   {"en", "en_us"},   {"ja", "ja_jp"},   {"ko", "ko_kr"},
        {"de", "de_de"},   {"fr", "fr_fr"},   {"es", "es_es"},   {"it", "it_it"},
        {"pt", "pt_br"},   {"ru", "ru_ru"},   {"nl", "nl_nl"},   {"pl", "pl_pl"},
        {"tr", "tr_tr"},   {"sv", "sv_se"},   {"da", "da_dk"},   {"fi", "fi_fi"},
        {"cs", "cs_cz"},   {"hu", "hu_hu"},   {"el", "el_gr"},   {"he", "he_il"},
        {"uk", "uk_ua"},   {"ro", "ro_ro"},   {"bg", "bg_bg"},   {"sk", "sk_sk"},
        {"sl", "sl_si"},   {"hr", "hr_hr"},   {"sr", "sr_rs"},   {"lt", "lt_lt"},
        {"lv", "lv_lv"},   {"et", "et_ee"},   {"ca", "ca_es"},   {"eu", "eu_eu"},
        {"gl", "gl_es"},   {"id", "id_id"},   {"ms", "ms_my"},   {"th", "th_th"},
        {"vi", "vi_vn"},   {"ar", "ar_sa"},   {"fa", "fa_ir"},   {"hi", "hi_in"},
        {"bn", "bn_bd"},   {"ta", "ta_in"},   {"ur", "ur_pk"},   {"be", "be_by"},
        {"ka", "ka_ge"},   {"az", "az_az"},   {"mk", "mk_mk"},   {"sq", "sq_al"},
        {"bs", "bs_ba"}};
    for (const auto& kv : alias)
        if (lang == kv.first) return kv.second;
    return "en_us";
}

// ---------------------------------------------------------------- 加载器 ----
struct LoaderVersion {
    std::string version;
    bool stable = false;
};

inline std::string loaderBase(const std::string& loader) {
    return loader == "quilt" ? "https://meta.quiltmc.org/v3" : "https://meta.fabricmc.net/v2";
}

inline bool loaderVersions(const std::string& loader, const fs::path& cacheDir,
                           std::vector<LoaderVersion>& out, std::string& err) {
    out.clear();
    std::string text;
    if (!mc263::dl::fetchText(loaderBase(loader) + "/versions/loader", "", cacheDir, 25, text, err)) return false;
    auto j = mc263::parseJson(text);
    if (!j) { err = "解析加载器版本失败: " + j.error(); return false; }
    if (!j->isArray()) { err = "加载器版本响应不是数组"; return false; }
    for (const JValue& v : j->array()) {
        LoaderVersion lv;
        if (const JValue* x = v.find("version"); x && x->isString()) lv.version = x->str();
        if (const JValue* st = v.find("stable"); st) lv.stable = st->boolean(false);
        if (!lv.version.empty()) out.push_back(std::move(lv));
    }
    err.clear();
    return !out.empty();
}

// group:artifact:version[:classifier] -> Maven 仓库里的相对路径
inline std::string mavenPath(const std::string& coord) {
    std::vector<std::string> parts;
    std::string cur;
    for (char ch : coord) {
        if (ch == ':') { parts.push_back(cur); cur.clear(); } else cur.push_back(ch);
    }
    parts.push_back(cur);
    if (parts.size() < 3) return {};
    std::string group = parts[0], artifact = parts[1], ver = parts[2];
    const std::string classifier = parts.size() > 3 ? parts[3] : "";
    for (char& ch : group) if (ch == '.') ch = '/';
    return group + "/" + artifact + "/" + ver + "/" + artifact + "-" + ver +
           (classifier.empty() ? "" : "-" + classifier) + ".jar";
}

// 装 Fabric / Quilt 加载器：抓 profile json，与原版 json 合并后写入 versions/<ver>+<loader>/
inline bool installLoader(const Layout& l, Config& c, const std::string& loader,
                          const std::string& loaderVer,
                          const std::function<void(const std::string&)>& note, std::string& err) {
    // 下拉框可能把 26.3+fabric 整个目录名当成版本；安装时只取前面的原版号
    std::string baseVersion = c.version;
    if (const auto plus = baseVersion.find('+'); plus != std::string::npos)
        baseVersion.resize(plus);
    const fs::path vanilla = l.versionJson(baseVersion);
    if (!fsx::isFile(vanilla)) {
        err = "先下载原版 " + baseVersion + "（要用它的 json 作基底）";
        return false;
    }
    const std::string base = loaderBase(loader);
    std::string profText;
    if (!mc263::dl::fetchText(base + "/versions/loader/" + baseVersion + "/" + loaderVer + "/profile/json",
                              "", l.configDir / "cache", 30, profText, err))
        return false;
    auto profRes = mc263::parseJson(profText);
    if (!profRes) { err = "profile json 解析失败: " + profRes.error(); return false; }
    JValue prof = std::move(*profRes);

    std::string baseText;
    if (auto r = fsx::readText(vanilla); !r) { err = r.error(); return false; }
    else baseText = std::move(*r);
    auto jsonRes = mc263::parseJson(baseText);
    if (!jsonRes) { err = "原版 json 解析失败: " + jsonRes.error(); return false; }
    JValue json = std::move(*jsonRes);

    const std::string dirName = baseVersion + "+" + loader;
    if (const JValue* mc = prof.find("mainClass"); mc && mc->isString())
        json.set("mainClass", *mc);
    json.set("id", JValue::stringV(dirName));

    JValue libs = JValue::arrayV();
    if (const JValue* vl = json.find("libraries"); vl && vl->isArray())
        for (const JValue& x : vl->array()) libs.push(x);

    std::vector<mc263::dl::Task> tasks;
    if (const JValue* pl = prof.find("libraries"); pl && pl->isArray()) {
        for (const JValue& lib : pl->array()) {
            const JValue* nm = lib.find("name");
            if (!nm || !nm->isString()) continue;
            const JValue* urlv = lib.find("url");
            const std::string repo = (urlv && urlv->isString() && !urlv->str().empty())
                                         ? urlv->str() : "https://maven.fabricmc.net/";
            const std::string path = mavenPath(nm->str());
            if (path.empty()) continue;
            const std::string url = repo + (repo.back() == '/' ? "" : "/") + path;

            JValue entry = JValue::objectV();
            entry.set("name", JValue::stringV(nm->str()));
            JValue art = JValue::objectV();
            art.set("path", JValue::stringV(path));
            art.set("url", JValue::stringV(url));
            JValue dl = JValue::objectV();
            dl.set("artifact", art);
            entry.set("downloads", dl);
            libs.push(entry);

            tasks.push_back(mc263::dl::Task{url, l.librariesDir / path, "", 0644, path});
        }
    }
    json.set("libraries", libs);

    // 写入版本目录
    const fs::path dir = l.versionsDir / dirName;
    if (auto r = fsx::makeDirs(dir); !r) { err = r.error(); return false; }
    if (auto r = fsx::writeText(dir / (dirName + ".json"), mc263::jsonDump(json)); !r) {
        err = r.error();
        return false;
    }

    if (note) note("下载加载器依赖 " + std::to_string(tasks.size()) + " 个");
    std::vector<std::string> failures;
    mc263::dl::runTasks(tasks, "", 8, 180, true, nullptr, failures);
    if (!failures.empty()) {
        err = "有 " + std::to_string(failures.size()) + " 个依赖下载失败，例如 " + failures.front();
        return false;
    }

    c.version = baseVersion;
    c.profile = loader;
    c.fabric = (loader == "fabric");
    err.clear();
    return true;
}

// 从已安装的 <游戏版本>+<加载器>/<id>.json 里读出加载器版本（找不到就返回空）
inline std::string installedLoaderVersion(const Layout& l, const std::string& gameVersion,
                                          const std::string& loader) {
    std::string dirName = gameVersion;
    if (dirName.find('+') == std::string::npos) dirName += "+" + loader;
    auto text = fsx::readText(l.versionJson(dirName));
    if (!text || text->empty()) return {};
    auto jr = mc263::parseJson(*text);
    if (!jr) return {};
    const JValue& j = *jr;
    const std::string prefix =
        loader == "quilt" ? "org.quiltmc:quilt-loader:" : "net.fabricmc:fabric-loader:";
    const JValue* libs = j.find("libraries");
    if (!libs || !libs->isArray()) return {};
    for (const JValue& lib : libs->array()) {
        const JValue* nm = lib.find("name");
        if (!nm || !nm->isString()) continue;
        const std::string name = nm->str();
        if (!name.starts_with(prefix)) continue;
        const std::string rest = name.substr(prefix.size());
        const auto colon = rest.find(':');
        return colon == std::string::npos ? rest : rest.substr(0, colon);
    }
    return {};
}

// ------------------------------------------------------------------ Java ----
struct JavaInfo {
    fs::path path;
    std::string version;
    std::string source;
    int major = 0;
    bool valid = false;
};

inline int captureJavaVersion(const fs::path& java, std::string& versionOut) {
    int fds[2];
    if (::pipe(fds) != 0) return -1;
    std::vector<std::string> a = {java.string(), "-version"};
    std::vector<char*> av;
    for (auto& s : a) av.push_back(s.data());
    av.push_back(nullptr);
    pid_t pid = ::fork();
    if (pid < 0) { ::close(fds[0]); ::close(fds[1]); return -1; }
    if (pid == 0) {
        ::dup2(fds[1], STDOUT_FILENO);
        ::dup2(fds[1], STDERR_FILENO);
        ::close(fds[0]); ::close(fds[1]);
        ::execv(java.c_str(), av.data());
        ::_exit(127);
    }
    ::close(fds[1]);
    FILE* f = ::fdopen(fds[0], "r");
    char buf[512];
    std::string all;
    while (std::fgets(buf, sizeof(buf), f)) all += buf;
    ::fclose(f);
    int st = 0;
    while (::waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    versionOut = all.substr(0, all.find('\n'));
    // 解析 "openjdk version \"25.0.1\"" / "java version \"1.8.0_412\""
    size_t q = all.find('"');
    if (q != std::string::npos) {
        size_t e = all.find('"', q + 1);
        if (e != std::string::npos) {
            std::string v = all.substr(q + 1, e - q - 1);
            versionOut = v;
            size_t dot = v.find('.');
            std::string first = dot == std::string::npos ? v : v.substr(0, dot);
            if (first == "1" && dot != std::string::npos) {
                size_t d2 = v.find('.', dot + 1);
                first = d2 == std::string::npos ? v.substr(dot + 1) : v.substr(dot + 1, d2 - dot - 1);
            }
            return std::atoi(first.c_str());
        }
    }
    return 0;
}

inline std::vector<JavaInfo> findJava(const Layout& l, const Config& c) {
    std::vector<fs::path> candidates;
    if (!c.javaPath.empty()) candidates.push_back(fs::path(c.javaPath));
    // Mojang 内嵌 JRE
    if (fsx::isDir(l.runtimeDir)) {
        std::error_code ec;
        for (fs::recursive_directory_iterator it(l.runtimeDir, ec), end; !ec && it != end; it.increment(ec)) {
            if (it->path().filename() == "java" && it->path().parent_path().filename() == "bin")
                candidates.push_back(it->path());
        }
    }
    std::string jh = fsx::env("JAVA_HOME");
    if (!jh.empty()) candidates.push_back(fs::path(jh) / "bin/java");
    std::string path = fsx::env("PATH");
    size_t st = 0;
    while (st < path.size()) {
        size_t e = path.find(':', st);
        std::string dir = path.substr(st, e == std::string::npos ? e : e - st);
        if (!dir.empty()) candidates.push_back(fs::path(dir) / "java");
        if (e == std::string::npos) break;
        st = e + 1;
    }
    if (fsx::isDir("/usr/lib/jvm")) {
        std::error_code ec;
        for (fs::directory_iterator it("/usr/lib/jvm", ec), end; !ec && it != end; it.increment(ec)) {
            if (it->is_directory()) candidates.push_back(it->path() / "bin/java");
        }
    }
    candidates.push_back("/usr/bin/java");

    std::vector<JavaInfo> out;
    std::vector<std::string> seen;
    for (const auto& p : candidates) {
        std::error_code ec;
        fs::path abs = fs::weakly_canonical(p, ec);
        if (ec || !fsx::isFile(p)) continue;
        std::string key = abs.string();
        if (std::find(seen.begin(), seen.end(), key) != seen.end()) continue;
        seen.push_back(key);
        JavaInfo ji;
        ji.path = p;
        std::string ver;
        ji.major = captureJavaVersion(p, ver);
        ji.version = ver;
        ji.valid = ji.major > 0 && ::access(p.c_str(), X_OK) == 0;
        std::string ps = p.string();
        if (!c.javaPath.empty() && ps == c.javaPath) ji.source = "配置指定";
        else if (ps.find(l.runtimeDir.string()) != std::string::npos) ji.source = "Mojang JRE";
        else if (!jh.empty() && ps.rfind(fs::path(jh).string(), 0) == 0) ji.source = "JAVA_HOME";
        else ji.source = "系统 PATH / JVM";
        out.push_back(ji);
    }
    std::sort(out.begin(), out.end(), [](const JavaInfo& a, const JavaInfo& b) { return a.major > b.major; });
    return out;
}

// 版本需要的 Java 主版本：Minecraft 26.x 要 25、1.20+ 要 21、1.17~1.19 要 17、更早要 8。
// 优先读已下载的 version json 里 javaVersion.majorVersion，没下载时按版本号推断。
inline int javaMajorForVersionName(const std::string& v) {
    int a = 0, b = -1, c = -1;
    if (std::sscanf(v.c_str(), "%d.%d.%d", &a, &b, &c) < 2) return 25;
    if (a >= 26) return 25;
    if (a == 1) {
        if (b >= 20) return 21;
        if (b >= 17) return 17;
        return 8;
    }
    return 25;
}

inline int requiredJavaMajor(const Layout& l, const std::string& version) {
    const int guess = javaMajorForVersionName(version);
    auto text = fsx::readText(l.versionJson(version));
    if (!text) return guess;
    auto jr = mc263::parseJson(*text);
    if (!jr) return guess;
    const JValue* jv = jr->find("javaVersion");
    const JValue* jm = jv ? jv->find("majorVersion") : nullptr;
    return jm ? static_cast<int>(jm->number(guess)) : guess;
}

// -------------------------------------------------------------- version ----
inline bool libAllowed(const JValue& lib, const std::string& arch) {
    const JValue* rules = lib.find("rules");
    if (!rules || !rules->isArray() || rules->array().empty()) return true;
    bool allowed = false;
    for (const JValue& r : rules->array()) {
        bool match = true;
        const JValue* os = r.find("os");
        if (os && os->isObject()) {
            const JValue* n = os->find("name");
            std::string name = n ? n->str() : "";
            if (!name.empty() && name != "linux" && name != "unix" && name != "unknown") match = false;
            const JValue* oa = os->find("arch");
            if (oa && oa->isString()) {
                std::string a = toLower(oa->str());
                if (arch == "aarch64" && a != "arm64" && a != "aarch64" && !a.empty()) match = false;
                if (arch == "x86_64" && (a == "arm64" || a == "aarch64" || a == "arm32")) match = false;
            }
        }
        if (r.find("features")) match = false;
        if (match) {
            const JValue* a = r.find("action");
            allowed = a ? a->str() == "allow" : true;
        }
    }
    return allowed;
}

struct VersionMeta {
    JValue json;
    std::string mainClass, assetIndex, id;
    int javaMajor = 0;
    std::vector<std::string> classpath;
    std::vector<fs::path> nativeJars;
    std::string error;
    bool ok() const { return error.empty(); }
};

inline VersionMeta loadVersion(const Layout& l, const Config& c) {
    VersionMeta m;
    const std::string vid = effectiveVersionId(l, c);
    fs::path vj = l.versionJson(vid);
    auto textRes = fsx::readText(vj);
    if (!textRes) { m.error = "缺少版本 json: " + vj.string(); return m; }
    auto parsed = mc263::parseJson(*textRes);
    if (!parsed) { m.error = "版本 json 解析失败: " + parsed.error(); return m; }
    m.json = std::move(*parsed);
    const JValue* id = m.json.find("id");
    m.id = id ? id->str() : c.version;
    const JValue* mc = m.json.find("mainClass");
    m.mainClass = mc ? mc->str() : "net.minecraft.client.main.Main";
    const JValue* ai = m.json.find("assetIndex");
    const JValue* aid = ai ? ai->find("id") : nullptr;
    m.assetIndex = aid ? aid->str() : c.version;
    const JValue* jv = m.json.find("javaVersion");
    const JValue* jm = jv ? jv->find("majorVersion") : nullptr;
    m.javaMajor = jm ? static_cast<int>(jm->number(21)) : 21;

    const JValue* libs = m.json.find("libraries");
    std::vector<std::string> keys = c.arch == "aarch64"
        ? std::vector<std::string>{"natives-linux-arm64", "natives-linux-aarch64", "natives-linux"}
        : std::vector<std::string>{"natives-linux", "natives-linux-x86_64"};
    if (libs && libs->isArray()) {
        for (const JValue& lib : libs->array()) {
            if (!libAllowed(lib, c.arch)) continue;
            const JValue* d = lib.find("downloads");
            if (!d || !d->isObject()) continue;
            const JValue* art = d->find("artifact");
            if (art && art->isObject()) {
                const JValue* path = art->find("path");
                if (path && !path->str().empty()) m.classpath.push_back((l.librariesDir / path->str()).string());
            }
            const JValue* cls = d->find("classifiers");
            if (cls && cls->isObject()) {
                for (const auto& key : keys) {
                    const JValue* cv = cls->find(key);
                    if (!cv) continue;
                    const JValue* p2 = cv->find("path");
                    if (p2 && !p2->str().empty()) m.nativeJars.push_back(l.librariesDir / p2->str());
                    break;
                }
            }
        }
    }
    // 加载器版本（26.3+fabric / +quilt）自己没有 client jar：安装时把父版本 json
    // 展平进了加载器 json（libraries / assetIndex 都在），但游戏本体仍然是
    // versions/<mc 版本>/<mc 版本>.jar。它必须进 classpath，否则 Knot 直接报
    // "Minecraft game provider couldn't locate the game!"。
    const fs::path ownJar = l.versionJar(vid);
    std::error_code jec;
    if (!c.profile.empty() || c.fabric) {
        if (fs::exists(ownJar, jec)) {
            m.classpath.push_back(ownJar.string());
        } else {
            const fs::path parentJar = l.versionJar(c.version);
            if (!fs::exists(parentJar, jec)) {
                m.error = "缺少客户端 jar: " + parentJar.string() + "（先下载 " + c.version + "）";
                return m;
            }
            m.classpath.push_back(parentJar.string());
        }
    } else {
        m.classpath.push_back(ownJar.string());
    }
    return m;
}

// ------------------------------------------------------------ 兼容性查验 ----
struct CheckItem {
    std::string name;
    bool ok = false;
    std::string detail;
};

inline std::vector<CheckItem> compatibility(const Layout& l, const Config& c,
                                            const std::vector<JavaInfo>& javas,
                                            bool checkNetwork = false) {
    std::vector<CheckItem> out;
    auto add = [&](std::string n, bool ok, std::string d) { out.push_back({std::move(n), ok, std::move(d)}); };
    const Status wr = l.writable();
    add("路径安全", wr.has_value(), wr ? "游戏目录与配置目录均在允许的沙箱内" : wr.error());

    std::string machine;
    struct utsname u{};
    if (uname(&u) == 0) machine = u.machine;
    add("系统架构", c.arch == detectArch(), machine + " / 目标 " + c.arch);

    int mem = systemMemoryMb();
    add("物理内存", mem >= 2048, mem ? std::to_string(mem) + " MB" : "无法读取 /proc/meminfo");

    uint64_t disk = freeDiskMb(l.appDir);
    add("可用磁盘", disk >= 2048, std::to_string(disk) + " MB");

    JavaInfo best;
    for (const auto& j : javas) if (j.valid) { best = j; break; }
    VersionMeta vm = loadVersion(l, c);
    int need = vm.ok() ? vm.javaMajor : 21;
    add("Java 运行时", best.valid && best.major >= need,
        best.valid ? best.version + " (" + best.source + ", 需 >= " + std::to_string(need) + ")"
                   : "未找到可用 Java，需 >= " + std::to_string(need));

    add("版本 json", vm.ok(), vm.ok() ? vm.id + " / " + vm.mainClass : vm.error);
    fs::path jar = l.versionJar(c.fabric ? c.version + "+fabric" : c.version);
    add("客户端 jar", fsx::isFile(jar), jar.string());
    fs::path idx2 = l.assetsDir / "indexes" / ((vm.ok() ? vm.assetIndex : c.version) + ".json");
    add("资源索引", fsx::isFile(idx2), idx2.string());

    size_t missing = 0;
    for (const auto& p : vm.classpath) if (!fsx::isFile(fs::path(p))) ++missing;
    add("依赖库", vm.ok() && missing == 0,
        vm.ok() ? "共 " + std::to_string(vm.classpath.size()) + " 项，缺失 " + std::to_string(missing)
                : "版本 json 未就绪");

    bool nativesOk = !vm.nativeJars.empty();
    for (const auto& p : vm.nativeJars) if (!fsx::isFile(p)) nativesOk = false;
    add("Linux natives", nativesOk,
        vm.nativeJars.empty() ? "版本 json 里没有 natives-linux classifier" : std::to_string(vm.nativeJars.size()) + " 个 natives jar");

    auto hasLib = [](const char* name) {
        std::vector<fs::path> dirs = {"/usr/lib64", "/usr/lib", "/lib64", "/lib"};
        for (const auto& d : dirs) if (fsx::isFile(d / name)) return true;
        return false;
    };
    bool gl = hasLib("libGL.so.1") || hasLib("libGL.so");
    bool x11 = hasLib("libX11.so.6") || hasLib("libX11.so");
    bool al = hasLib("libasound.so.2") || hasLib("libasound.so");
    add("图形/音频库", gl && x11 && al,
        std::string("libGL ") + (gl ? "✓" : "✗") + " · libX11 " + (x11 ? "✓" : "✗") +
        " · libasound " + (al ? "✓" : "✗"));

    if (checkNetwork) {
        std::vector<std::string> a = {"curl", "-sS", "-o", "/dev/null", "-w", "%{http_code}",
                                      "--max-time", "8",
                                      "https://piston-meta.mojang.com/mc/game/version_manifest_v2.json"};
        std::vector<char*> av;
        for (auto& s : a) av.push_back(s.data());
        av.push_back(nullptr);
        int fds[2];
        ::pipe(fds);
        pid_t pid = ::fork();
        if (pid == 0) {
            ::dup2(fds[1], STDOUT_FILENO);
            int dn = ::open("/dev/null", O_WRONLY);
            if (dn >= 0) { ::dup2(dn, STDERR_FILENO); ::close(dn); }
            ::close(fds[0]); ::close(fds[1]);
            ::execvp("curl", av.data());
            ::_exit(127);
        }
        ::close(fds[1]);
        char b[32] = {0};
        ssize_t n = ::read(fds[0], b, sizeof(b) - 1);
        (void)n;
        ::close(fds[0]);
        int st = 0;
        while (::waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
        add("官方下载源", std::string(b) == "200", "HTTP " + std::string(b));
    }
    return out;
}

// -------------------------------------------------------------- 启动命令 ----
struct LaunchPlan {
    std::vector<std::string> argv;
    std::string classpath;
    std::string mainClass;
    fs::path workDir;
    std::string error;
    bool ok() const { return error.empty() && !argv.empty(); }
};

inline bool extractNatives(const std::vector<fs::path>& jars, const fs::path& dir, std::string& err) {
    if (auto r = fsx::makeDirs(dir); !r) { err = r.error(); return false; }
    for (const auto& jar : jars) {
        if (!fsx::isFile(jar)) continue;
        mc263::zip::Archive ar;
        if (!ar.openFile(jar, err)) { err.clear(); continue; }
        for (const auto& e : ar.entries()) {
            std::string name = e.name;
            size_t slash = name.find_last_of('/');
            std::string base = slash == std::string::npos ? name : name.substr(slash + 1);
            if (base.find(".so") == std::string::npos) continue;
            std::vector<uint8_t> data;
            std::string e2;
            if (!ar.read(e, data, e2)) continue;
            fs::path out = dir / base;
            std::ofstream f(out, std::ios::binary);
            if (f) { f.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size())); }
            ::chmod(out.c_str(), 0755);
        }
    }
    err.clear();
    return true;
}

inline LaunchPlan buildLaunchPlan(const Layout& l, const Config& c, const JavaInfo& java) {
    LaunchPlan p;
    p.workDir = l.gameDir;
    if (!java.valid) { p.error = "没有可用的 Java 运行时"; return p; }
    VersionMeta vm = loadVersion(l, c);
    if (!vm.ok()) { p.error = vm.error; return p; }
    if (auto r = l.ensure(); !r) { p.error = "无法创建运行目录: " + r.error(); return p; }
    fs::path natives = l.nativesDir / effectiveVersionId(l, c);
    std::string err;
    if (!extractNatives(vm.nativeJars, natives, err)) { p.error = err; return p; }

    // 版本隔离（始终开启，不提供关闭）：每个版本自己的 gameDir，存档 / mods / 资源包互不影响
    const fs::path isolated = isolatedGameDir(l, c);
    if (auto r = fsx::makeDirs(isolated); !r) { p.error = "无法创建版本目录: " + r.error(); return p; }
    for (const char* sub : {"mods", "saves", "resourcepacks", "shaderpacks", "logs"}) {
        if (auto r = fsx::makeDirs(isolated / sub); !r) {
            p.error = "无法创建 " + std::string(sub) + ": " + r.error();
            return p;
        }
    }
    p.workDir = isolated;

    for (const auto& s : vm.classpath) {
        if (!p.classpath.empty()) p.classpath += ":";
        p.classpath += s;
    }
    p.mainClass = vm.mainClass;
    p.argv.push_back(java.path.string());
    if (!c.autoMemory) {  // 自动模式下不传 -Xmx/-Xms，让 JVM 按物理内存自己定
        if (c.minMemoryMb > 0) p.argv.push_back(c.xmsString());
        p.argv.push_back(c.xmxString());
    }
    for (const auto& a : c.extraJvmArgs) p.argv.push_back(a);
    p.argv.push_back("-Djava.library.path=" + natives.string());
    p.argv.push_back("-Dorg.lwjgl.librarypath=" + natives.string());
    p.argv.push_back("-Djna.tmpdir=" + natives.string());
    p.argv.push_back("-Dio.netty.native.workdir=" + natives.string());
    p.argv.push_back("-cp");
    p.argv.push_back(p.classpath);
    p.argv.push_back(vm.mainClass);
    p.argv.insert(p.argv.end(), {
        "--username", c.username.empty() ? "Player" : c.username,
        "--version", vm.id,
        "--gameDir", isolated.string(),
        "--assetsDir", l.assetsDir.string(),
        "--assetIndex", vm.assetIndex,
        "--language", c.language.empty() ? detectSystemLanguage() : c.language,
        "--accessToken", "0",
        "--userType", "legacy",
        "--versionType", "release",
    });
    return p;
}

// ------------------------------------------------------------ 本地版本 ----
inline std::vector<std::string> availableVersions(const Layout& l) {
    std::vector<std::string> out;
    if (!fsx::isDir(l.versionsDir)) return out;
    std::error_code ec;
    for (fs::directory_iterator it(l.versionsDir, ec), end; !ec && it != end; it.increment(ec)) {
        if (!it->is_directory()) continue;
        std::string name = it->path().filename().string();
        if (fsx::isFile(it->path() / (name + ".json"))) out.push_back(name);
    }
    std::sort(out.begin(), out.end());
    return out;
}

// -------------------------------------------------------------- 在线下载 ----
// Qt 应用内嵌下载能力：只依赖系统 curl CLI，不再依赖 Python / 外部下载器。
struct DownloadProgress {
    std::string stage, label, note;
    size_t done = 0, total = 0;
    bool ok = true;
};
using ProgressFn = std::function<void(const DownloadProgress&)>;

enum class DownloadMode { Install, Verify };

struct DownloadOptions {
    DownloadMode mode = DownloadMode::Install;
    size_t limit = 0;  // 0 = 不限制；仅测试使用（assets / runtime）
};

struct DownloadResult {
    bool ok = false;
    bool cancelled = false;
    size_t checked = 0;   // verify 检查过的文件数
    size_t bad = 0;       // verify 发现的缺失/损坏数
    size_t downloaded = 0;
    size_t cached = 0;
    size_t failed = 0;
    std::string error;
};

inline std::vector<std::string> onlineVersions(const std::string& mirror,
                                               const fs::path& cacheDir,
                                               bool snapshots, size_t limit,
                                               std::string& err) {
    std::string text;
    if (!mc263::dl::fetchText("https://piston-meta.mojang.com/mc/game/version_manifest_v2.json",
                              mirror, cacheDir, 30, text, err)) return {};
    auto jr = mc263::parseJson(text);
    if (!jr) return {};
    std::vector<std::string> out;
    const JValue* vs = jr->find("versions");
    if (vs && vs->isArray()) {
        const size_t cap = limit == 0 ? (snapshots ? 30 : 20) : limit;
        for (const JValue& v : vs->array()) {
            const JValue* t = v.find("type");
            const JValue* id = v.find("id");
            if (!t || !id) continue;
            const std::string type = t->str();
            if (type != "release" && !(snapshots && type == "snapshot")) continue;
            out.push_back(id->str());
            if (out.size() >= cap) break;
        }
    }
    return out;
}

inline std::string latestSnapshot(const std::string& mirror, const fs::path& cacheDir,
                                  std::string& err) {
    std::string text;
    if (!mc263::dl::fetchText("https://piston-meta.mojang.com/mc/game/version_manifest_v2.json",
                              mirror, cacheDir, 30, text, err)) return {};
    auto jr = mc263::parseJson(text);
    if (!jr) return {};
    const JValue* latest = jr->find("latest");
    const JValue* snap = latest ? latest->find("snapshot") : nullptr;
    return snap ? snap->str() : std::string{};
}

// 版本/资源清单只下载一次，失败时返回 false 并保留可读错误。
inline bool fetchManifest(const std::string& mirror, const fs::path& cache, JValue& out,
                          std::string& err, const mc263::dl::CancelFn& cancelled = {}) {
    std::string text;
    if (!mc263::dl::fetchText("https://piston-meta.mojang.com/mc/game/version_manifest_v2.json",
                              mirror, cache, 60, text, err, cancelled))
        return false;
    auto jr = mc263::parseJson(text);
    if (!jr) { err = jr.error(); return false; }
    out = std::move(*jr);
    return true;
}

inline std::string baseGameVersion(std::string v) {
    if (const auto plus = v.find('+'); plus != std::string::npos) v.resize(plus);
    return v;
}

inline DownloadResult downloadAll(const Layout& l, const Config& c,
                                  const ProgressFn& onProgress,
                                  const DownloadOptions& opt = {},
                                  const mc263::dl::CancelFn& cancelled = {}) {
    DownloadResult result;
    if (auto r = l.ensure(); !r) { result.error = r.error(); return result; }
    std::string err;
    fs::path cache = l.configDir / "cache";
    if (auto r = fsx::makeDirs(cache); !r) { result.error = r.error(); return result; }
    const std::set<std::string> comps(c.components.begin(), c.components.end());
    auto want = [&](const char* k) { return comps.contains(k); };
    std::atomic<size_t> downloaded{0}, cached{0}, failed{0};
    bool cancelHit = false;
    const size_t jobs = std::max(1, std::min(16, c.jobs));

    auto isCancelled = [&] { return cancelHit || (cancelled && cancelled()); };
    auto emit = [&](const char* stage, const std::string& label, bool ok, const std::string& note) {
        if (onProgress) onProgress({stage, label, note, 1, 1, ok});
    };
    auto finish = [&]() {
        result.downloaded = downloaded.load();
        result.cached = cached.load();
        result.failed = failed.load();
        result.cancelled = cancelHit;
        result.ok = !result.cancelled && result.failed == 0 && result.error.empty();
        if (!result.ok && result.error.empty())
            result.error = result.cancelled ? "已取消" : std::to_string(result.failed) + " 个文件下载失败";
        return result;
    };
    auto run = [&](const char* stage, std::vector<mc263::dl::Task>& tasks,
                   bool onlyMissing) -> size_t {
        if (tasks.empty()) return 0;
        std::vector<std::string> failures;
        bool stageCancelled = false;
        auto cb = [&](size_t d, size_t t, const std::string& label, bool ok,
                      const std::string& note) {
            if (note == "cached") cached.fetch_add(1);
            else if (ok) downloaded.fetch_add(1);
            if (onProgress) onProgress({stage, label, note, d, t, ok});
        };
        const size_t f = mc263::dl::runTasks(tasks, c.mirror, jobs, 300, onlyMissing,
                                             cb, failures, cancelled, &stageCancelled);
        if (stageCancelled || isCancelled()) cancelHit = true;
        failed.fetch_add(f);
        return f;
    };

    // 任务构造：install 与 verify 共用，避免两套路径规则漂移。
    auto addJar = [&](std::vector<mc263::dl::Task>& tasks, const JValue& vj,
                      const std::string& wanted, bool include) {
        if (!include) return;
        const JValue* dls = vj.find("downloads");
        const JValue* client = dls ? dls->find("client") : nullptr;
        if (!client) return;
        const JValue* u = client->find("url");
        const JValue* s = client->find("sha1");
        if (u) tasks.push_back({u->str(), l.versionJar(wanted), s ? s->str() : "",
                                0644, wanted + ".jar"});
    };
    auto addLibraries = [&](std::vector<mc263::dl::Task>& tasks, const JValue& vj,
                            bool include) {
        if (!include) return;
        const std::vector<std::string> keys = c.arch == "aarch64"
            ? std::vector<std::string>{"natives-linux-arm64", "natives-linux-aarch64", "natives-linux"}
            : std::vector<std::string>{"natives-linux", "natives-linux-x86_64"};
        const JValue* libs = vj.find("libraries");
        if (!libs || !libs->isArray()) return;
        for (const JValue& lib : libs->array()) {
            if (!libAllowed(lib, c.arch)) continue;
            const JValue* d = lib.find("downloads");
            if (!d || !d->isObject()) continue;
            auto add = [&](const JValue* art) {
                if (!art || !art->isObject()) return;
                const JValue* path = art->find("path");
                const JValue* url = art->find("url");
                const JValue* sha = art->find("sha1");
                if (path && url && !path->str().empty())
                    tasks.push_back({url->str(), l.librariesDir / path->str(),
                                     sha ? sha->str() : "", 0644, path->str()});
            };
            add(d->find("artifact"));
            const JValue* cls = d->find("classifiers");
            if (cls && cls->isObject()) {
                for (const auto& k : keys) {
                    const JValue* cv = cls->find(k);
                    if (cv) { add(cv); break; }
                }
            }
        }
    };
    auto addAssets = [&](std::vector<mc263::dl::Task>& tasks, const JValue& idx,
                         size_t limit) {
        const JValue* objs = idx.find("objects");
        if (!objs || !objs->isObject()) return;
        for (const auto& kv : objs->object()) {
            const JValue* h = kv.second.find("hash");
            if (!h || h->str().size() < 3) continue;
            const std::string hash = h->str();
            tasks.push_back({"https://resources.download.minecraft.net/" + hash.substr(0, 2) + "/" + hash,
                             l.assetsDir / "objects" / hash.substr(0, 2) / hash,
                             hash, 0644, kv.first});
            if (limit && tasks.size() >= limit) break;
        }
    };

    // ------------------------------------------------------------ verify ----
    if (opt.mode == DownloadMode::Verify) {
        const std::string wanted = baseGameVersion(c.version);
        auto vtextRes = fsx::readText(l.versionJson(wanted));
        if (!vtextRes || vtextRes->empty()) {
            result.error = "本地没有 " + wanted + " 的版本 json，先下载这个版本再校验";
            return finish();
        }
        auto vjRes = mc263::parseJson(*vtextRes);
        if (!vjRes) { result.error = "版本 json 解析失败: " + vjRes.error(); return finish(); }
        JValue vj = std::move(*vjRes);
        const JValue* aid = vj.find("assetIndex");
        const std::string assetId = aid && aid->find("id") ? aid->find("id")->str() : wanted;
        const fs::path idxPath = l.assetsDir / "indexes" / (assetId + ".json");

        std::vector<mc263::dl::Task> baseTasks;
        addJar(baseTasks, vj, wanted, want("jar"));
        addLibraries(baseTasks, vj, want("libraries"));
        if (want("assets") && aid) {
            const JValue* u = aid->find("url");
            const JValue* s = aid->find("sha1");
            if (u) baseTasks.push_back({u->str(), idxPath, s ? s->str() : "",
                                        0644, assetId + ".json"});
        }
        auto verifyPhase = [&](const char* stage, std::vector<mc263::dl::Task>& tasks) {
            if (tasks.empty()) return;
            auto pr = mc263::dl::probeTasks(tasks, jobs, cancelled,
                [&](size_t checked, size_t total, size_t bad) {
                    emit(stage, "校验 " + std::to_string(checked) + "/" + std::to_string(total) +
                                    "，异常 " + std::to_string(bad), true, "");
                });
            if (pr.cancelled || isCancelled()) cancelHit = true;
            result.checked += pr.checked;
            result.bad += pr.bad;
            emit(stage, "校验 " + std::to_string(pr.checked) + "/" + std::to_string(tasks.size()) +
                            "，异常 " + std::to_string(pr.bad), true, "");
            if (!pr.broken.empty() && !cancelHit) run(stage, pr.broken, false);
        };
        verifyPhase("verify", baseTasks);
        if (cancelHit) return finish();

        if (want("assets") && aid && fsx::isFile(idxPath)) {
            auto idxRes = fsx::readText(idxPath);
            if (!idxRes) { result.error = "asset index 解析失败: " + idxRes.error(); return finish(); }
            auto idxParsed = mc263::parseJson(*idxRes);
            if (!idxParsed) { result.error = "asset index 解析失败: " + idxParsed.error(); return finish(); }
            JValue idx = std::move(*idxParsed);
            std::vector<mc263::dl::Task> objects;
            addAssets(objects, idx, opt.limit);
            verifyPhase("assets", objects);
        } else if (want("assets") && aid) {
            result.error = "asset index 缺失，无法校验资源";
        }
        if (!result.error.empty()) return finish();
        if (cancelHit) return finish();
        emit("summary", "检查 " + std::to_string(result.checked) + " 项，异常 " +
                            std::to_string(result.bad) + "，补下失败 " +
                            std::to_string(result.failed), true, "");
        return finish();
    }

    // ----------------------------------------------------------- install ----
    // 1) 版本清单与版本 json
    JValue manifest;
    if (!fetchManifest(c.mirror, cache, manifest, err, cancelled)) {
        if (cancelled && cancelled()) cancelHit = true;
        result.error = "版本清单下载失败: " + err;
        return finish();
    }
    std::string wanted = baseGameVersion(c.version);
    if (wanted == "latest" || wanted == "latest-snapshot") {
        const JValue* latest = manifest.find("latest");
        const JValue* rel =
            latest ? latest->find(wanted == "latest-snapshot" ? "snapshot" : "release") : nullptr;
        wanted = rel ? rel->str() : "26.3";
    }
    const JValue* versions = manifest.find("versions");
    const JValue* entry = nullptr;
    if (versions && versions->isArray()) {
        for (const JValue& v : versions->array()) {
            const JValue* id = v.find("id");
            if (id && id->str() == wanted) { entry = &v; break; }
        }
    }
    if (!entry) { result.error = "版本清单中找不到 " + wanted; return finish(); }
    const JValue* vurl = entry->find("url");
    const JValue* vsha = entry->find("sha1");
    if (!vurl) { result.error = "版本清单缺少 " + wanted + " 的下载地址"; return finish(); }
    std::vector<mc263::dl::Task> metaTasks;
    metaTasks.push_back({vurl->str(), l.versionJson(wanted), vsha ? vsha->str() : "",
                         0644, wanted + ".json"});
    if (run("version", metaTasks, true) > 0 || cancelHit) {
        if (!cancelHit) result.error = "版本 json 下载失败";
        return finish();
    }

    auto vtextRes = fsx::readText(l.versionJson(wanted));
    if (!vtextRes) { result.error = "版本 json 读取失败: " + vtextRes.error(); return finish(); }
    auto vjRes = mc263::parseJson(*vtextRes);
    if (!vjRes) { result.error = "版本 json 解析失败: " + vjRes.error(); return finish(); }
    JValue vj = std::move(*vjRes);
    const JValue* aid = vj.find("assetIndex");
    const std::string assetId = aid && aid->find("id") ? aid->find("id")->str() : wanted;
    emit("version", "已解析版本 " + wanted + " / assetIndex " + assetId, true, "");

    // 2) 客户端 jar + libraries（含 natives-linux）
    std::vector<mc263::dl::Task> libTasks;
    addJar(libTasks, vj, wanted, want("jar"));
    addLibraries(libTasks, vj, want("libraries"));
    run("libraries", libTasks, true);
    if (cancelHit) return finish();

    // 3) asset index + 资源对象
    if (want("assets") && aid) {
        const JValue* iu = aid->find("url");
        const JValue* ish = aid->find("sha1");
        fs::path idxPath = l.assetsDir / "indexes" / (assetId + ".json");
        std::vector<mc263::dl::Task> idxTasks;
        if (iu) idxTasks.push_back({iu->str(), idxPath, ish ? ish->str() : "",
                                    0644, assetId + ".json"});
        if (run("asset-index", idxTasks, true) > 0 || cancelHit) {
            if (!cancelHit) result.error = "asset index 下载失败";
            return finish();
        }
        auto idxRes = fsx::readText(idxPath);
        if (!idxRes) { result.error = "asset index 解析失败: " + idxRes.error(); return finish(); }
        auto idxParsed = mc263::parseJson(*idxRes);
        if (!idxParsed) { result.error = "asset index 解析失败: " + idxParsed.error(); return finish(); }
        JValue idx = std::move(*idxParsed);
        std::vector<mc263::dl::Task> tasks;
        addAssets(tasks, idx, opt.limit);
        run("assets", tasks, true);
        if (cancelHit) return finish();
    }

    // 4) Mojang 官方 Java 运行时
    if (want("runtime") && c.arch != "aarch64") {
        std::string rtText;
        if (!mc263::dl::fetchText("https://launchermeta.mojang.com/v1/products/java-runtime/"
                                  "2ec0cc96c44e5a76b9c8b7c39df7210883d12871/all.json",
                                  c.mirror, cache, 60, rtText, err, cancelled)) {
            if (cancelled && cancelled()) cancelHit = true;
            result.error = "JRE 清单下载失败: " + err;
            return finish();
        }
        auto rtRes = mc263::parseJson(rtText);
        if (!rtRes) { result.error = "JRE 清单解析失败: " + rtRes.error(); return finish(); }
        JValue rt = std::move(*rtRes);
        const JValue* jv = vj.find("javaVersion");
        const JValue* cmpName = jv ? jv->find("component") : nullptr;
        const std::string component = cmpName ? cmpName->str() : "java-runtime-epsilon";
        const JValue* plat = rt.find("linux");
        const JValue* cmp = plat ? plat->find(component) : nullptr;
        const JValue* first = (cmp && cmp->isArray() && !cmp->array().empty())
            ? &cmp->array()[0] : nullptr;
        const JValue* mf = first ? first->find("manifest") : nullptr;
        const JValue* murl = mf ? mf->find("url") : nullptr;
        if (!murl) { result.error = "找不到 " + component + " 的运行时清单"; return finish(); }
        std::string mfText;
        if (!mc263::dl::fetchText(murl->str(), c.mirror, cache, 60, mfText, err, cancelled)) {
            if (cancelled && cancelled()) cancelHit = true;
            result.error = "运行时文件清单下载失败: " + err;
            return finish();
        }
        auto filesRes = mc263::parseJson(mfText);
        if (!filesRes) { result.error = "运行时文件清单解析失败: " + filesRes.error(); return finish(); }
        JValue files = std::move(*filesRes);
        const JValue* fobj = files.find("files");
        fs::path rtRoot = l.runtimeDir / component;
        std::vector<mc263::dl::Task> tasks;
        if (fobj && fobj->isObject()) {
            for (const auto& kv : fobj->object()) {
                const JValue* type = kv.second.find("type");
                const std::string t = type ? type->str() : "file";
                if (t == "directory") { (void)fsx::makeDirs(rtRoot / kv.first); continue; }
                const JValue* downloads = kv.second.find("downloads");
                const JValue* raw = downloads ? downloads->find("raw") : nullptr;
                const JValue* u = raw ? raw->find("url") : nullptr;
                const JValue* s = raw ? raw->find("sha1") : nullptr;
                if (!u) continue;
                const JValue* exe = kv.second.find("executable");
                tasks.push_back({u->str(), rtRoot / kv.first, s ? s->str() : "",
                                 exe && exe->boolean() ? 0755u : 0644u, kv.first});
                if (opt.limit && tasks.size() >= opt.limit) break;
            }
        }
        run("runtime", tasks, true);
        fs::path java = rtRoot / "bin" / "java";
        if (fsx::isFile(java)) ::chmod(java.c_str(), 0755);
    }

    return finish();
}


// --------------------------------------------------- 本地文件管理（mods/资源）----
// mods、resourcepacks、shaderpacks 都是「一个目录 + 文件」，禁用 = 加 .disabled 后缀
// （Minecraft 只认 .jar / .zip，所以 .disabled 会被忽略，相当于关掉）。
struct LocalEntry {
    fs::path path;
    std::string name;   // 显示名（去掉 .disabled）
    bool enabled = true;
    bool isDir = false;
    uint64_t size = 0;
};

inline std::vector<LocalEntry> listEntries(const fs::path& dir) {
    std::vector<LocalEntry> out;
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) return out;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        LocalEntry e;
        e.path = it->path();
        e.isDir = it->is_directory(ec);
        e.name = e.path.filename().string();
        if (!e.isDir && e.path.extension() == ".disabled") {
            e.enabled = false;
            e.name = e.path.stem().string();
        }
        if (!e.isDir) e.size = static_cast<uint64_t>(fs::file_size(e.path, ec));
        out.push_back(std::move(e));
    }
    std::sort(out.begin(), out.end(),
              [](const LocalEntry& a, const LocalEntry& b) { return a.name < b.name; });
    return out;
}

// 启用/禁用：filename <-> filename.disabled
inline bool setEntryEnabled(const fs::path& p, bool on, std::string& err) {
    const std::string cur = p.string();
    const bool isDisabled = p.extension() == ".disabled";
    if (on && !isDisabled) { err.clear(); return true; }
    if (!on && isDisabled) { err.clear(); return true; }
    fs::path target = on ? fs::path(cur.substr(0, cur.size() - std::string(".disabled").size()))
                         : fs::path(cur + ".disabled");
    std::error_code ec;
    fs::rename(p, target, ec);
    if (ec) { err = "重命名失败: " + ec.message(); return false; }
    err.clear();
    return true;
}

// 启动日志：<noteDir>/launch-<标签>-<YYYYmmdd-HHMMSS>.log
inline fs::path newLogPath(const fs::path& noteDir, const std::string& tag, std::string& err) {
    if (auto r = fsx::makeDirs(noteDir); !r) { err = r.error(); return {}; }
    std::string safe;
    for (char c : tag) safe.push_back((std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '-' || c == '_') ? c : '-');
    if (safe.empty()) safe = "mc263";
    std::time_t t = std::time(nullptr);
    std::tm tmv{};
    localtime_r(&t, &tmv);
    char buf[32];
    std::strftime(buf, sizeof buf, "%Y%m%d-%H%M%S", &tmv);
    return noteDir / ("launch-" + safe + "-" + buf + ".log");
}

// 只保留最近 keep 个 *.log（按文件名里的时间戳排序，够用）
inline int pruneLogs(const fs::path& noteDir, int keep) {
    std::error_code ec;
    if (!fs::is_directory(noteDir, ec)) return 0;
    std::vector<fs::path> logs;
    for (fs::directory_iterator it(noteDir, ec), end; !ec && it != end; it.increment(ec)) {
        if (it->is_regular_file(ec) && it->path().extension() == ".log") logs.push_back(it->path());
    }
    std::sort(logs.begin(), logs.end());
    int removed = 0;
    if (static_cast<int>(logs.size()) > keep) {
        const auto extra = static_cast<long>(logs.size()) - keep;
        for (long i = 0; i < extra; ++i) {
            std::error_code rec;
            if (fs::remove(logs[static_cast<size_t>(i)], rec)) ++removed;
        }
    }
    return removed;
}

// ---------------------------------------------------------------- 回收站 ----
// 删除不可逆最容易出事（尤其是世界存档），所以统一先进回收站：
//   <gameDir>/trash/<时间戳>/
//       origin.txt   原始父目录（一行）
//       data/<名字>  被删的文件或目录
// 恢复 = 把 data 挪回 origin.txt 记的目录。元数据用纯文本而不是 JSON，
// 出问题时用户能直接看懂、手工挪回去，不依赖这个程序。
struct TrashItem {
    fs::path dir;       // trash/<时间戳>
    fs::path payload;   // trash/<时间戳>/data/<名字>
    fs::path origin;    // 原始父目录
    fs::path original;  // 原始完整路径
    std::string name;
    std::string when;   // 时间戳目录名
    uint64_t size = 0;
    bool isDir = false;
};

inline fs::path trashRoot(const Layout& l) { return l.gameDir / "trash"; }

inline std::string trashStamp() {
    const std::time_t t = std::time(nullptr);
    std::tm tmv{};
    localtime_r(&t, &tmv);
    char buf[32];
    std::strftime(buf, sizeof buf, "%Y%m%d-%H%M%S", &tmv);
    return buf;
}

inline bool pathInside(const fs::path& child, const fs::path& parent) {
    std::error_code ec;
    const std::string c = fs::absolute(child, ec).lexically_normal().string();
    const std::string p = fs::absolute(parent, ec).lexically_normal().string();
    if (c == p) return true;
    return c.size() > p.size() && c.compare(0, p.size(), p) == 0 && c[p.size()] == '/';
}

// 挪进回收站；moved 返回落点（trash/<时间戳>/data/<名字>）
inline bool moveToTrash(const fs::path& src, const fs::path& root, fs::path& moved,
                        std::string& err) {
    err.clear();
    std::error_code ec;
    if (src.empty() || src.filename().empty()) { err = "路径不合法"; return false; }
    if (!fs::exists(src, ec)) { err = "目标不存在"; return false; }
    if (pathInside(src, root)) { err = "源路径已经在回收站里"; return false; }
    if (auto r = fsx::makeDirs(root); !r) { err = r.error(); return false; }

    const std::string stamp = trashStamp();
    fs::path dir = root / stamp;
    for (int i = 2; fs::exists(dir, ec); ++i) dir = root / (stamp + "-" + std::to_string(i));
    if (auto r = fsx::makeDirs(dir / "data"); !r) { err = r.error(); return false; }
    {
        std::ofstream o(dir / "origin.txt");
        o << fs::absolute(src).parent_path().string() << "\n";
    }
    const fs::path target = dir / "data" / src.filename();
    fs::rename(src, target, ec);
    if (ec) {
        // 跨设备（游戏目录在另一个分区）时 rename 会失败，退化成 copy + delete
        std::error_code ec2;
        if (fs::is_directory(src, ec2))
            fs::copy(src, target, fs::copy_options::recursive | fs::copy_options::copy_symlinks, ec2);
        else
            fs::copy_file(src, target, fs::copy_options::overwrite_existing, ec2);
        if (ec2) {
            err = "移动到回收站失败: " + ec2.message();
            std::error_code ign;
            fs::remove_all(dir, ign);
            return false;
        }
        std::error_code ign;
        fs::remove_all(src, ign);
    }
    moved = target;
    return true;
}

inline std::vector<TrashItem> listTrash(const fs::path& root) {
    std::vector<TrashItem> out;
    std::error_code ec;
    if (!fs::is_directory(root, ec)) return out;
    for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
        if (!it->is_directory(ec)) continue;
        TrashItem t;
        t.dir = it->path();
        t.when = t.dir.filename().string();
        std::error_code ec2;
        for (fs::directory_iterator dit(t.dir / "data", ec2), dend; !ec2 && dit != dend;
             dit.increment(ec2)) {
            t.payload = dit->path();
            break;
        }
        if (t.payload.empty()) continue;   // 目录被手工改坏就跳过，不删它
        t.name = t.payload.filename().string();
        t.isDir = fs::is_directory(t.payload, ec2);
        t.size = t.isDir ? fsx::dirSize(t.payload) : fsx::fileSize(t.payload);
        std::string origin;
        if (auto r = fsx::readText(t.dir / "origin.txt"); r) origin = std::move(*r);
        while (!origin.empty() && (origin.back() == '\n' || origin.back() == '\r')) origin.pop_back();
        if (!origin.empty()) t.origin = fs::path(origin);
        t.original = t.origin.empty() ? t.payload : t.origin / t.name;
        out.push_back(std::move(t));
    }
    std::sort(out.begin(), out.end(),
              [](const TrashItem& a, const TrashItem& b) { return a.when > b.when; });
    return out;
}

// 恢复：目标已存在就加 " (2)" 后缀，绝不覆盖
inline bool restoreTrash(const TrashItem& item, std::string& err) {
    err.clear();
    std::error_code ec;
    if (!fs::exists(item.payload, ec)) { err = "回收站里找不到这个文件"; return false; }
    const fs::path destDir = item.origin.empty() ? item.payload.parent_path() : item.origin;
    if (auto r = fsx::makeDirs(destDir); !r) { err = r.error(); return false; }
    fs::path dest = destDir / item.name;
    for (int i = 2; fs::exists(dest, ec); ++i) {
        const std::string stem = item.payload.stem().string();
        const std::string ext = item.payload.extension().string();
        dest = destDir / (stem + " (" + std::to_string(i) + ")" + ext);
    }
    fs::rename(item.payload, dest, ec);
    if (ec) {
        std::error_code ec2;
        if (item.isDir)
            fs::copy(item.payload, dest, fs::copy_options::recursive | fs::copy_options::copy_symlinks, ec2);
        else
            fs::copy_file(item.payload, dest, fs::copy_options::overwrite_existing, ec2);
        if (ec2) { err = "恢复失败: " + ec2.message(); return false; }
        std::error_code ign;
        fs::remove_all(item.payload, ign);
    }
    std::error_code ign;
    fs::remove_all(item.dir, ign);
    return true;
}

inline uint64_t trashSize(const fs::path& root) {
    uint64_t total = 0;
    for (const auto& t : listTrash(root)) total += t.size;
    return total;
}

// 清空；freed 返回释放的字节数，返回值是被删的条目数
inline int emptyTrash(const fs::path& root, uint64_t& freed) {
    freed = 0;
    int removed = 0;
    std::error_code ec;
    if (!fs::is_directory(root, ec)) return 0;
    for (const auto& t : listTrash(root)) {
        freed += t.size;
        std::error_code rec;
        const auto n = fs::remove_all(t.dir, rec);
        if (!rec) removed += static_cast<int>(n);
    }
    return removed;
}


// ------------------------------------------------------------ 崩溃摘要 ----
// 游戏异常退出时，用户只会说"打不开"。把能定位问题的东西拼成一份：
// 本次启动日志、游戏 latest.log、JVM 的 hs_err、最新 crash-report。
// 每份只留最后 200 行，整份控制在几百 KB 内，方便直接贴出来。
inline std::string tailLines(const std::string& text, std::size_t keep) {
    std::size_t seen = 0;
    for (std::size_t i = text.size(); i > 0;) {
        --i;
        if (text[i] == '\n' && ++seen > keep) return text.substr(i + 1);
    }
    return text;
}

inline fs::path collectCrashReport(const Layout& l, const std::string& versionTag,
                                   const fs::path& launchLog, int exitCode, std::string& err) {
    err.clear();
    const fs::path noteDir = l.gameDir / "note";
    if (auto r = fsx::makeDirs(noteDir); !r) { err = r.error(); return {}; }

    std::time_t t = std::time(nullptr);
    std::tm tmv{};
    localtime_r(&t, &tmv);
    char when[32];
    std::strftime(when, sizeof when, "%Y-%m-%d %H:%M:%S", &tmv);

    struct utsname u{};
    const std::string sys = uname(&u) == 0
                                ? std::string(u.sysname) + " " + u.release + " " + u.machine
                                : "(未知)";

    std::ostringstream out;
    out << "mc263 崩溃摘要\n"
        << "时间   : " << when << "\n"
        << "版本   : " << versionTag << "\n"
        << "退出码 : " << exitCode << "\n"
        << "系统   : " << sys << "\n"
        << "游戏目录: " << l.gameDir.string() << "\n";

    auto addFile = [&out](const fs::path& p, const char* title) {
        std::error_code ec;
        if (p.empty() || !fs::is_regular_file(p, ec)) return;
        auto textRes = fsx::readText(p);
        if (!textRes) return;
        const std::string& text = *textRes;
        const std::string tail = tailLines(text, 200);
        out << "\n===== " << title << ": " << p.string();
        if (tail.size() < text.size()) out << "（只保留最后 200 行）";
        out << " =====\n" << tail << "\n";
    };

    const fs::path vdir = l.versionDir(versionTag);
    addFile(launchLog, "本次启动日志");
    addFile(vdir / "logs" / "latest.log", "游戏日志");
    for (const fs::path& dir : {vdir, l.gameDir, l.gameDir / "logs"}) {
        std::error_code ec;
        for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
            if (it->path().filename().string().rfind("hs_err", 0) == 0) addFile(it->path(), "JVM 崩溃日志");
        }
    }
    {
        std::error_code ec;
        fs::path newest;
        for (fs::directory_iterator it(vdir / "crash-reports", ec), end; !ec && it != end; it.increment(ec)) {
            if (!it->is_regular_file(ec)) continue;
            if (newest.empty() || it->last_write_time() > fs::last_write_time(newest)) newest = it->path();
        }
        addFile(newest, "Minecraft crash-report");
    }

    std::string safe;
    for (char c : versionTag)
        safe.push_back((std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '-' || c == '_')
                           ? c
                           : '-');
    if (safe.empty()) safe = "mc263";
    char stamp[32];
    std::strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", &tmv);
    const fs::path outPath = noteDir / ("crash-" + safe + "-" + stamp + ".txt");
    {
        std::ofstream o(outPath);
        if (!o) { err = "写不了 " + outPath.string(); return {}; }
        o << out.str();
    }

    // 只留最近 10 份，别让 note/ 越堆越大
    std::vector<fs::path> reports;
    std::error_code ec;
    for (fs::directory_iterator it(noteDir, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = it->path().filename().string();
        if (it->is_regular_file(ec) && name.rfind("crash-", 0) == 0 && it->path().extension() == ".txt")
            reports.push_back(it->path());
    }
    std::sort(reports.begin(), reports.end());
    if (reports.size() > 10) {
        for (std::size_t i = 0; i + 10 < reports.size(); ++i) {
            std::error_code ign;
            fs::remove(reports[i], ign);
        }
    }
    return outPath;
}

// ------------------------------------------------------------ 游戏语言 ----
inline std::string effectiveGameLanguage(const Config& c) {
    return c.language.empty() ? detectSystemLanguage() : c.language;
}

// Minecraft 以 options.txt 里的 lang: 为准，--language 只在没有 options.txt 时起作用。
// 所以要把启动器选的语言写进当前版本目录的 options.txt；其他行原样保留。
inline bool applyGameLanguage(const fs::path& isolated, const std::string& lang, std::string& err) {
    if (lang.empty()) { err = "语言为空"; return false; }
    if (auto r = fsx::makeDirs(isolated); !r) { err = r.error(); return false; }
    const fs::path f = isolated / "options.txt";
    std::vector<std::string> lines;
    std::error_code ec;
    if (fs::is_regular_file(f, ec)) {
        std::ifstream in(f);
        if (!in) { err = "读不了 " + f.string(); return false; }
        std::string line;
        while (std::getline(in, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            lines.push_back(line);
        }
    }
    bool replaced = false;
    for (auto& l : lines) {
        if (l.rfind("lang:", 0) == 0) { l = "lang:" + lang; replaced = true; }
    }
    if (!replaced) lines.push_back("lang:" + lang);
    std::ofstream out(f, std::ios::trunc);
    if (!out) { err = "写不了 " + f.string(); return false; }
    for (const auto& l : lines) out << l << '\n';
    err.clear();
    return true;
}

// ------------------------------------------------------ 主题来源（Noctalia）----
// Noctalia（Quickshell 桌面外壳）把 Material You 色板渲染成一份扁平 TOML：
//   primary = "#004890"
//   background = "#f9f9ff"
// 本机这份在 ~/.cache/nyxuri/palette.toml（由 Noctalia 的 user template 渲染）。
// 启动器直接读它就能跟壁纸 / 明暗模式同步，不需要链接任何 M3 生成库。

inline std::string trimCopy(const std::string& s) {
    std::size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
    return s.substr(a, b - a);
}

inline int hexNibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

inline bool isHexColor(const std::string& s) {
    if (s.size() != 7 && s.size() != 9) return false;  // #RRGGBB 或带 alpha 的 #RRGGBBAA
    if (s[0] != '#') return false;
    for (std::size_t i = 1; i < s.size(); ++i)
        if (hexNibble(s[i]) < 0) return false;
    return true;
}

// 0..255 的感知亮度；非法值返回 -1
inline int hexLuma(const std::string& hex) {
    if (hex.size() < 7 || hex[0] != '#') return -1;
    int v[3] = {0, 0, 0};
    for (int i = 0; i < 3; ++i) {
        int hi = hexNibble(hex[1 + i * 2]), lo = hexNibble(hex[2 + i * 2]);
        if (hi < 0 || lo < 0) return -1;
        v[i] = hi * 16 + lo;
    }
    return (v[0] * 299 + v[1] * 587 + v[2] * 114) / 1000;
}

struct M3Palette {
    bool ok = false;
    std::string path;
    std::map<std::string, std::string> colors;

    std::string get(const std::string& key, const std::string& fallback = "") const {
        auto it = colors.find(key);
        return (it != colors.end() && !it->second.empty()) ? it->second : fallback;
    }
    // 只认「够用」的色板：背景、正文、强调色齐了才算数
    bool valid() const {
        return ok && !get("background").empty() && !get("on_surface").empty() &&
               !get("primary").empty();
    }
    bool dark() const {
        const int l = hexLuma(get("background", get("surface")));
        return l >= 0 && l < 128;
    }
};

inline M3Palette parseM3Palette(const std::string& text, const std::string& path = "") {
    M3Palette p;
    p.path = path;
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        line = trimCopy(line);
        if (line.empty() || line[0] == '#') continue;  // 注释
        const auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string key = trimCopy(line.substr(0, eq));
        std::string val = trimCopy(line.substr(eq + 1));
        if (val.size() >= 2 && (val.front() == '"' || val.front() == '\'')) {
            const char q = val.front();
            if (val.back() == q) val = val.substr(1, val.size() - 2);
        }
        if (key.empty() || !isHexColor(val)) continue;
        std::transform(key.begin(), key.end(), key.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        p.colors[key] = val;
    }
    p.ok = !p.colors.empty();
    return p;
}

// 找色板的顺序：MC263_PALETTE 覆盖 → nyxuri 缓存 → noctalia 缓存 → noctalia 配置目录
inline std::vector<std::string> paletteCandidates() {
    std::vector<std::string> out;
    const std::string forced = fsx::env("MC263_PALETTE");
    if (!forced.empty()) out.push_back(forced);
    std::string cache = fsx::env("XDG_CACHE_HOME");
    if (cache.empty()) cache = fsx::home() + "/.cache";
    std::string cfg = fsx::env("XDG_CONFIG_HOME");
    if (cfg.empty()) cfg = fsx::home() + "/.config";
    out.push_back(cache + "/nyxuri/palette.toml");
    out.push_back(cache + "/noctalia/palette.toml");
    out.push_back(cfg + "/noctalia/palette.toml");
    return out;
}

inline M3Palette loadM3Palette(const std::string& path) {
    std::error_code ec;
    if (path.empty() || !fs::is_regular_file(path, ec)) return {};
    std::ifstream f(path);
    if (!f) return {};
    std::ostringstream ss;
    ss << f.rdbuf();
    return parseM3Palette(ss.str(), path);
}

inline M3Palette findM3Palette() {
    for (const auto& path : paletteCandidates()) {
        M3Palette p = loadM3Palette(path);
        if (p.valid()) return p;
    }
    return {};
}

// niri 会话：NIRI_SOCKET 最可靠；没有时再从 XDG_CURRENT_DESKTOP / XDG_SESSION_DESKTOP 认
inline bool isNiriSession() {
    if (!fsx::env("NIRI_SOCKET").empty()) return true;
    std::string d = fsx::env("XDG_CURRENT_DESKTOP") + " " + fsx::env("XDG_SESSION_DESKTOP");
    std::transform(d.begin(), d.end(), d.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return d.find("niri") != std::string::npos;
}

} // namespace mc263::core
