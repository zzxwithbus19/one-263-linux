// launcher_core.hpp -- HMCL 式启动器的纯 C++23 核心（不依赖 Qt，可独立单测）
//
// 目录形态：[appDir/mc264-qt ELF][appDir/minecraft/ 游戏目录][appDir/.mc264/ 配置]
// 职责：路径布局与守卫、配置读写、Java 探测、兼容性查验、启动命令拼装、下载命令拼装。
// Qt 界面只负责展示与后台执行，全部逻辑在这里，便于离线测试。
#pragma once

#include "download.hpp"
#include "fs_util.hpp"
#include "mini_json.hpp"
#include "mini_zip.hpp"
#include "safe_path.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <functional>
#include <set>
#include <map>
#include <optional>
#include <sstream>
#include <cctype>
#include <cerrno>
#include <cstdint>
#include <ctime>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <chrono>
#include <vector>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/select.h>
#include <sys/statvfs.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#if defined(__APPLE__)
// macOS 没有 /proc/meminfo：内存实况要走 mach（psutil 的 arch/osx/mem.c、
// htop 的 darwin/Platform.c 都是这套），见下面 readMemInfo 的 Darwin 分支
#include <mach/host_info.h>
#include <mach/mach.h>
#include <sys/sysctl.h>
#endif

namespace mc264::core {

namespace fs = std::filesystem;
namespace fsx = mc264::fsx;
using mc264::JValue;

inline std::string detectArch() {
#ifdef _WIN32
    SYSTEM_INFO info{};
    GetNativeSystemInfo(&info);
    if (info.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_ARM64) return "aarch64";
    return "x86_64";
#else
    struct utsname u{};
    if (uname(&u) == 0 && (std::string(u.machine) == "aarch64" || std::string(u.machine) == "arm64"))
        return "aarch64";
    return "x86_64";
#endif
}

inline const char* hostOsName() {
#ifdef _WIN32
    return "windows";
#elif defined(__APPLE__)
    return "osx";
#else
    return "linux";
#endif
}

inline char classpathSeparator() {
#ifdef _WIN32
    return ';';
#else
    return ':';
#endif
}

inline const char* javaBinaryName() {
#ifdef _WIN32
    return "java.exe";
#else
    return "java";
#endif
}

inline std::vector<std::string> nativeClassifiers(const std::string& arch) {
#ifdef _WIN32
    return arch == "aarch64"
        ? std::vector<std::string>{"natives-windows-arm64", "natives-windows"}
        : std::vector<std::string>{"natives-windows", "natives-windows-x86_64", "natives-windows-64"};
#elif defined(__APPLE__)
    return arch == "aarch64"
        ? std::vector<std::string>{"natives-macos-arm64", "natives-osx-arm64", "natives-osx", "natives-macos"}
        : std::vector<std::string>{"natives-osx", "natives-macos"};
#else
    return arch == "aarch64"
        ? std::vector<std::string>{"natives-linux-arm64", "natives-linux-aarch64", "natives-linux"}
        : std::vector<std::string>{"natives-linux", "natives-linux-x86_64"};
#endif
}
inline std::string toLower(std::string s) {
    for (char& c : s) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return s;
}
inline uint64_t freeDiskMb(const fs::path& p) {
#ifdef _WIN32
    ULARGE_INTEGER available{}, total{}, free{};
    if (!GetDiskFreeSpaceExW(p.c_str(), &available, &total, &free)) return 0;
    return available.QuadPart / (1024 * 1024);
#else
    struct statvfs v{};
    if (statvfs(p.c_str(), &v) != 0) return 0;
    return static_cast<uint64_t>(v.f_bavail) * v.f_frsize / (1024 * 1024);
#endif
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

#if defined(__APPLE__)
// Darwin 口径（照 psutil arch/osx/mem.c，它注释里说明与 Zabbix 同算法）：
//   总量    = sysctl(hw.memsize)
//   页数    = host_statistics64(HOST_VM_INFO64) × hw.pagesize
//   仅可用  = free + inactive      （对应 Linux 的 MemAvailable：可回收的都算上）
//   程序占用 = 总量 - 仅可用
//   缓存    = inactive             （macOS 可回收的文件页落在 inactive）
//   free    = free - speculative   （减掉推测预取，跟 `free` 命令对得上）
// buffers 在 macOS 没有对应物，保持 0，不硬凑。
inline MemInfo readMemInfo() {
    MemInfo m;
    uint64_t total = 0;
    size_t len = sizeof(total);
    if (sysctlbyname("hw.memsize", &total, &len, nullptr, 0) != 0) return m;
    int pageSize = 0;
    len = sizeof(pageSize);
    if (sysctlbyname("hw.pagesize", &pageSize, &len, nullptr, 0) != 0 || pageSize <= 0)
        pageSize = 4096;

    mach_port_t host = mach_host_self();
    vm_statistics64_data_t vm{};
    mach_msg_type_number_t count = HOST_VM_INFO64_COUNT;
    const kern_return_t kr = host_statistics64(host, HOST_VM_INFO64,
                                               reinterpret_cast<host_info64_t>(&vm), &count);
    mach_port_deallocate(mach_task_self(), host);
    if (kr != KERN_SUCCESS) return m;

    constexpr uint64_t mb = 1024ull * 1024ull;
    auto bytes = [pageSize](natural_t pages) {
        return static_cast<uint64_t>(pages) * static_cast<uint64_t>(pageSize);
    };
    const uint64_t freeB = bytes(vm.free_count);
    const uint64_t specB = bytes(vm.speculative_count);
    const uint64_t inactiveB = bytes(vm.inactive_count);

    m.totalMb = total / mb;
    m.freeMb = (freeB > specB ? freeB - specB : 0) / mb;
    m.cachedMb = inactiveB / mb;
    m.availableMb = (freeB + inactiveB) / mb;
    if (m.availableMb > m.totalMb) m.availableMb = m.totalMb;
    m.usedMb = m.totalMb > m.availableMb ? m.totalMb - m.availableMb : 0;
    return m;
}
#elif defined(_WIN32)
inline MemInfo readMemInfo() {
    MemInfo m;
    MEMORYSTATUSEX state{};
    state.dwLength = sizeof(state);
    if (!GlobalMemoryStatusEx(&state)) return m;
    constexpr uint64_t mb = 1024ull * 1024ull;
    m.totalMb = state.ullTotalPhys / mb;
    m.freeMb = state.ullAvailPhys / mb;
    m.availableMb = m.freeMb;
    m.usedMb = m.totalMb > m.availableMb ? m.totalMb - m.availableMb : 0;
    return m;
}
#else
inline MemInfo readMemInfo() {
    std::ifstream in("/proc/meminfo");
    std::stringstream ss;
    ss << in.rdbuf();
    return parseMemInfo(ss.str());
}
#endif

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
    fs::path configDir;     // appDir/.mc264
    fs::path configFile;    // configDir/config.json
    fs::path versionsDir, librariesDir, assetsDir, runtimeDir, modsDir, nativesDir;
    mc264::safe::Policy policy;

    static Layout at(const fs::path& root, const std::string& gameDirOverride = "") {
        Layout l;
        l.appDir = root;
        // 应用目录本身就是可信沙箱根（用户要求游戏目录建在应用目录下）
        std::string envRoot = fsx::env("MC264_SANDBOX_ROOT");
        l.policy.sandboxRoot = envRoot.empty() ? l.appDir : mc264::safe::normalize(fsx::fromUtf8(envRoot));
        l.policy.allowOutside = fsx::env("MC264_ALLOW_OUTSIDE") == "1";
        l.gameDir = gameDirOverride.empty()
                        ? l.appDir / "minecraft"
                        : mc264::safe::normalize(fsx::fromUtf8(gameDirOverride));
        // 用户在界面里自己选的游戏目录可能落在 ~ 下（沙箱根之外），显式选择就认它，
        // 但仍然拒绝 /etc、/usr 这类系统关键路径。
        if (!gameDirOverride.empty() && !mc264::safe::isCritical(l.gameDir))
            l.policy.extraRoots.push_back(l.gameDir);
        l.configDir = l.appDir / ".mc264";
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
        return at(mc264::safe::normalize(exe).parent_path(), gameDirOverride);
    }
    [[nodiscard]] Status writable() const {
        for (const fs::path& p : {gameDir, configDir}) {
            if (auto r = mc264::safe::checkWrite(p, policy); !r) return fail(r.error());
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

    JValue toJson() const;
    static Config fromJson(const JValue& j);
    // 枚举回退 / 默认值 / 内存下限；fromJson 末尾统一调用，单测可直接打靶
    void normalize();
    [[nodiscard]] Status load(const fs::path& p) {
        auto text = fsx::readText(p);
        if (!text) return fail(text.error());
        auto j = mc264::parseJson(*text);
        if (!j) return fail(j.error());
        *this = fromJson(*j);
        return {};
    }
    [[nodiscard]] Status save(const fs::path& p) const {
        if (auto r = fsx::makeDirs(p.parent_path()); !r) return r;
        return fsx::writeText(p, mc264::jsonDump(toJson()));
    }
    std::string xmxString() const { return "-Xmx" + std::to_string(memoryMb) + "M"; }
    std::string xmsString() const { return minMemoryMb > 0 ? "-Xms" + std::to_string(minMemoryMb) + "M" : ""; }
};

// 配置字段表：一次定义，读写共用；数组顺序即 JSON 键顺序（与旧输出完全一致）。
struct ConfigField {
    std::string_view name;
    JValue (*encode)(const Config&);
    void (*decode)(Config&, const JValue*);   // v 为空或类型不符时保持原值
};

inline constexpr std::array<ConfigField, 18> kConfigFields{{
    {"version", [](const Config& c) { return JValue::stringV(c.version); },
                 [](Config& c, const JValue* v) { if (v && v->isString()) c.version = v->str(); }},
    {"username", [](const Config& c) { return JValue::stringV(c.username); },
                  [](Config& c, const JValue* v) { if (v && v->isString()) c.username = v->str(); }},
    {"javaPath", [](const Config& c) { return JValue::stringV(c.javaPath); },
                  [](Config& c, const JValue* v) { if (v && v->isString()) c.javaPath = v->str(); }},
    {"mirror", [](const Config& c) { return JValue::stringV(c.mirror); },
                [](Config& c, const JValue* v) { if (v && v->isString()) c.mirror = v->str(); }},
    {"arch", [](const Config& c) { return JValue::stringV(c.arch); },
              [](Config& c, const JValue* v) { if (v && v->isString()) c.arch = v->str(); }},
    {"gameDir", [](const Config& c) { return JValue::stringV(c.gameDir); },
                 [](Config& c, const JValue* v) { if (v && v->isString()) c.gameDir = v->str(); }},
    {"autoMemory", [](const Config& c) { return JValue::booleanV(c.autoMemory); },
                    [](Config& c, const JValue* v) { if (v) c.autoMemory = v->boolean(true); }},
    {"memoryMb", [](const Config& c) { return JValue::numberV(c.memoryMb); },
                  [](Config& c, const JValue* v) { if (v) c.memoryMb = static_cast<int>(v->number(4096)); }},
    {"minMemoryMb", [](const Config& c) { return JValue::numberV(c.minMemoryMb); },
                     [](Config& c, const JValue* v) { if (v) c.minMemoryMb = static_cast<int>(v->number(0)); }},
    {"jobs", [](const Config& c) { return JValue::numberV(c.jobs); },
              [](Config& c, const JValue* v) { if (v) c.jobs = static_cast<int>(v->number(10)); }},
    {"fabric", [](const Config& c) { return JValue::booleanV(c.fabric); },
                [](Config& c, const JValue* v) { if (v) c.fabric = v->boolean(false); }},
    {"profile", [](const Config& c) { return JValue::stringV(c.profile); },
                 [](Config& c, const JValue* v) { if (v && v->isString()) c.profile = v->str(); }},
    {"language", [](const Config& c) { return JValue::stringV(c.language); },
                  [](Config& c, const JValue* v) { if (v && v->isString()) c.language = v->str(); }},
    {"appliedLanguage", [](const Config& c) { return JValue::stringV(c.appliedLanguage); },
                         [](Config& c, const JValue* v) { if (v && v->isString()) c.appliedLanguage = v->str(); }},
    {"gameDisplay", [](const Config& c) { return JValue::stringV(c.gameDisplay); },
                     [](Config& c, const JValue* v) { if (v && v->isString()) c.gameDisplay = v->str(); }},
    {"themeSource", [](const Config& c) { return JValue::stringV(c.themeSource); },
                     [](Config& c, const JValue* v) { if (v && v->isString()) c.themeSource = v->str(); }},
    {"extraJvmArgs",
     [](const Config& c) {
         JValue a = JValue::arrayV();
         for (const auto& s : c.extraJvmArgs) a.push(JValue::stringV(s));
         return a;
     },
     [](Config& c, const JValue* v) {
         if (v && v->isArray()) {
             c.extraJvmArgs.clear();
             for (const auto& x : v->array()) if (x.isString()) c.extraJvmArgs.push_back(x.str());
         }
     }},
    {"components",
     [](const Config& c) {
         JValue a = JValue::arrayV();
         for (const auto& s : c.components) a.push(JValue::stringV(s));
         return a;
     },
     [](Config& c, const JValue* v) {
         if (v && v->isArray()) {
             c.components.clear();
             for (const auto& x : v->array()) if (x.isString()) c.components.push_back(x.str());
         }
     }},
}};

inline void Config::normalize() {
    // 枚举白名单：非法值一律回到 auto（旧行为）
    if (themeSource != "auto" && themeSource != "system" && themeSource != "noctalia")
        themeSource = "auto";
    if (gameDisplay != "auto" && gameDisplay != "wayland" && gameDisplay != "x11")
        gameDisplay = "auto";
    for (auto& [id, opt] : versionOptions) {
        if (opt.gameDisplay != "auto" && opt.gameDisplay != "wayland" && opt.gameDisplay != "x11")
            opt.gameDisplay = "auto";
    }
    if (version.empty()) version = "26.3";
    if (arch.empty()) arch = detectArch();
    if (memoryMb < 256) memoryMb = 256;
}

inline JValue Config::toJson() const {
    JValue j = JValue::objectV();
    for (const ConfigField& f : kConfigFields) j.set(f.name, f.encode(*this));
    // versionOptions 是 map<id, 结构体>，嵌套结构特殊，保留手写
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

inline Config Config::fromJson(const JValue& j) {
    Config c;
    for (const ConfigField& f : kConfigFields) f.decode(c, j.find(f.name));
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
            c.versionOptions[id] = std::move(opt);
        }
    }
    c.normalize();
    return c;
}

// ------------------------------------------------------- PrismLauncher ----
// Prism 的版本 id 直接用实例文件夹名（如 "26.4.1 Fabric"），游戏目录是该实例的 minecraft/，
// 这样 mods / saves / config 直接沿用玩家在 Prism 里的内容，不另做版本隔离目录。
inline std::string prismDataRoot() {
    std::vector<fs::path> cands;
    const std::string overrideDir = fsx::env("MC264_PRISM_DIR");
    if (!overrideDir.empty()) cands.push_back(fsx::fromUtf8(overrideDir));
    const fs::path home = fsx::fromUtf8(fsx::home());
#ifdef _WIN32
    for (const char* key : {"APPDATA", "LOCALAPPDATA"}) {
        const std::string base = fsx::env(key);
        if (!base.empty()) cands.push_back(fsx::fromUtf8(base) / "PrismLauncher");
    }
#else
    const std::string xdg = fsx::env("XDG_DATA_HOME");
    cands.push_back((xdg.empty() ? home / ".local" / "share" : fsx::fromUtf8(xdg)) / "PrismLauncher");
    cands.push_back(home / ".var" / "app" / "org.prismlauncher.PrismLauncher" / "data" / "PrismLauncher");
#endif
    for (const auto& d : cands)
        if (fsx::isDir(d / "instances")) return fsx::toUtf8(d);
    return {};
}

// 只做路径合法性 + 文件存在性检查，不解析 JSON（versionDirName 每次都会调）
inline fs::path prismInstanceDir(const std::string& id) {
    if (id.empty() || id == "." || id == ".." ||
        id.find('/') != std::string::npos || id.find('\\') != std::string::npos) return {};
    const std::string root = prismDataRoot();
    if (root.empty()) return {};
    const fs::path d = fsx::fromUtf8(root) / "instances" / fsx::fromUtf8(id);
    return fsx::isFile(d / "mmc-pack.json") ? d : fs::path{};
}

struct PrismInstanceInfo {
    std::string id, name, mcVersion, loader, loaderVersion, javaPath, assetIndex;
    fs::path dir, gameDir, librariesDir, assetsDir;
    int javaMajor = 0;
};

inline std::optional<PrismInstanceInfo> prismInstance(const std::string& id) {
    const fs::path dir = prismInstanceDir(id);
    if (dir.empty()) return std::nullopt;
    const fs::path root = dir.parent_path().parent_path();
    auto packRes = fsx::readText(dir / "mmc-pack.json");
    if (!packRes) return std::nullopt;
    auto pack = mc264::parseJson(*packRes);
    if (!pack) return std::nullopt;

    PrismInstanceInfo pi;
    pi.id = id;
    pi.name = id;
    pi.dir = dir;
    pi.librariesDir = root / "libraries";
    pi.assetsDir = root / "assets";
    pi.gameDir = fsx::isDir(dir / "minecraft") || !fsx::isDir(dir / ".minecraft")
                     ? dir / "minecraft" : dir / ".minecraft";

    if (auto cfgText = fsx::readText(dir / "instance.cfg")) {
        std::istringstream in(*cfgText);
        std::string line;
        while (std::getline(in, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            const auto eq = line.find('=');
            if (eq == std::string::npos) continue;
            const std::string k = line.substr(0, eq), v = line.substr(eq + 1);
            if (k == "name" && !v.empty()) pi.name = v;
            else if (k == "JavaPath" && !v.empty()) pi.javaPath = v;
        }
    }

    const JValue* comps = pack->find("components");
    if (!comps || !comps->isArray()) return std::nullopt;
    for (const JValue& c : comps->array()) {
        const std::string uid = c.find("uid") ? c.find("uid")->str() : "";
        const std::string ver = c.find("version") ? c.find("version")->str() : "";
        if (uid == "net.minecraft") pi.mcVersion = ver;
        else if (uid == "net.fabricmc.fabric-loader") { pi.loader = "fabric"; pi.loaderVersion = ver; }
        else if (uid == "net.neoforged") { pi.loader = "neoforge"; pi.loaderVersion = ver; }
        else if (uid == "net.minecraftforge") { pi.loader = "forge"; pi.loaderVersion = ver; }
        else if (uid == "org.quiltmc.quilt-loader") { pi.loader = "quilt"; pi.loaderVersion = ver; }
    }
    if (pi.mcVersion.empty()) return std::nullopt;

    if (auto mt = fsx::readText(root / "meta" / "net.minecraft" / fsx::fromUtf8(pi.mcVersion + ".json"))) {
        if (auto mj = mc264::parseJson(*mt)) {
            if (const JValue* cmj = mj->find("compatibleJavaMajors"); cmj && cmj->isArray() && !cmj->array().empty())
                pi.javaMajor = static_cast<int>(cmj->array()[0].number(0));
            if (const JValue* ai = mj->find("assetIndex")) {
                if (ai->isObject()) {
                    const JValue* aid = ai->find("id");
                    pi.assetIndex = aid ? aid->str() : "";
                } else pi.assetIndex = ai->str();
            }
        }
    }
    return pi;
}

inline std::vector<PrismInstanceInfo> prismInstances() {
    std::vector<PrismInstanceInfo> out;
    const std::string root = prismDataRoot();
    if (root.empty()) return out;
    std::error_code ec;
    for (fs::directory_iterator it(fsx::fromUtf8(root) / "instances", ec), end; !ec && it != end; it.increment(ec)) {
        if (!it->is_directory()) continue;
        if (auto pi = prismInstance(fsx::toUtf8(it->path().filename()))) out.push_back(std::move(*pi));
    }
    std::sort(out.begin(), out.end(), [](const PrismInstanceInfo& a, const PrismInstanceInfo& b) { return a.id < b.id; });
    return out;
}

// Maven name: group:artifact:version[:classifier] -> 相对 libraries/ 的 jar 路径。
// Prism 原生库把 natives-<os> 写进了 artifact 段，按 name 拼出的路径与磁盘文件一致。
inline fs::path mavenLocalRel(const std::string& name, const std::string& artPath = {}) {
    if (!artPath.empty()) return fsx::fromUtf8(artPath);
    std::vector<std::string> parts;
    size_t st = 0;
    while (true) {
        const size_t p = name.find(':', st);
        parts.push_back(name.substr(st, p == std::string::npos ? p : p - st));
        if (p == std::string::npos) break;
        st = p + 1;
    }
    if (parts.size() < 3 || parts[0].empty() || parts[1].empty() || parts[2].empty()) return {};
    std::string group = parts[0];
    std::replace(group.begin(), group.end(), '.', '/');
    std::string fn = parts[1] + "-" + parts[2];
    if (parts.size() > 3 && !parts[3].empty()) fn += "-" + parts[3];
    return fsx::fromUtf8(group + "/" + parts[1] + "/" + parts[2] + "/" + fn + ".jar");
}

// 版本目录名：装了加载器就是 <版本>+<profile>
inline std::string versionDirName(const Config& c) {
    if (!prismInstanceDir(c.version).empty()) return c.version;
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
    if (const fs::path pd = prismInstanceDir(c.version); !pd.empty())
        return fsx::isDir(pd / "minecraft") || !fsx::isDir(pd / ".minecraft")
                   ? pd / "minecraft" : pd / ".minecraft";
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
    const fs::path configured = fsx::fromUtf8(currentCfg);
    if (!currentCfg.empty() && (existsDir(configured) || currentCfg == fsx::toUtf8(l.gameDir)))
        cands.push_back(configured);
    cands.push_back(l.gameDir);  // 永远保留：正在用的目录，哪怕还没创建
    const fs::path home = fsx::fromUtf8(fsx::home());
    if (existsDir(home / ".minecraft")) cands.push_back(home / ".minecraft");
#ifdef _WIN32
    const std::string appData = fsx::env("APPDATA");
    if (!appData.empty() && existsDir(fsx::fromUtf8(appData) / ".minecraft"))
        cands.push_back(fsx::fromUtf8(appData) / ".minecraft");
#else
    const std::string xdg = fsx::env("XDG_DATA_HOME");
    const fs::path xdgDir =
        (xdg.empty() ? home / ".local" / "share" : fsx::fromUtf8(xdg)) / "mc264" / "minecraft";
    if (existsDir(xdgDir)) cands.push_back(xdgDir);
#endif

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
                    const std::string n = fsx::toUtf8(it->path().filename());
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
#ifdef _WIN32
    if (raw.empty()) {
        wchar_t locale[LOCALE_NAME_MAX_LENGTH]{};
        if (GetUserDefaultLocaleName(locale, LOCALE_NAME_MAX_LENGTH) > 0)
            raw = mc264::proc::narrow(locale);
    }
#endif
    if (raw.empty()) return "en_us";
    std::replace(raw.begin(), raw.end(), '-', '_');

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

[[nodiscard]] inline Result<std::vector<LoaderVersion>> loaderVersions(std::string_view loader,
                                                                      const fs::path& cacheDir) {
    auto text = mc264::dl::fetchText(loaderBase(std::string(loader)) + "/versions/loader", "",
                                     cacheDir, 25);
    if (!text) return fail(text.error());
    auto j = mc264::parseJson(*text);
    if (!j) return fail("解析加载器版本失败: " + j.error());
    if (!j->isArray()) return fail("加载器版本响应不是数组");
    std::vector<LoaderVersion> out;
    for (const JValue& v : j->array()) {
        LoaderVersion lv;
        if (const JValue* x = v.find("version"); x && x->isString()) lv.version = x->str();
        if (const JValue* st = v.find("stable"); st) lv.stable = st->boolean(false);
        if (!lv.version.empty()) out.push_back(std::move(lv));
    }
    if (out.empty()) return fail("加载器版本列表为空");
    return out;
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
[[nodiscard]] inline Status installLoader(const Layout& l, Config& c, std::string_view loader,
                                         std::string_view loaderVer,
                                         const std::function<void(const std::string&)>& note = {}) {
    // 下拉框可能把 26.3+fabric 整个目录名当成版本；安装时只取前面的原版号
    std::string baseVersion = c.version;
    if (const auto plus = baseVersion.find('+'); plus != std::string::npos)
        baseVersion.resize(plus);
    const fs::path vanilla = l.versionJson(baseVersion);
    if (!fsx::isFile(vanilla))
        return fail("先下载原版 " + baseVersion + "（要用它的 json 作基底）");
    const std::string base = loaderBase(std::string(loader));
    auto profText = mc264::dl::fetchText(base + "/versions/loader/" + baseVersion + "/" +
                                            std::string(loaderVer) + "/profile/json", "",
                                         l.configDir / "cache", 30);
    if (!profText) return fail(profText.error());
    auto profRes = mc264::parseJson(*profText);
    if (!profRes) return fail("profile json 解析失败: " + profRes.error());
    JValue prof = std::move(*profRes);

    auto baseRes = fsx::readText(vanilla);
    if (!baseRes) return fail(baseRes.error());
    std::string baseText = std::move(*baseRes);
    auto jsonRes = mc264::parseJson(baseText);
    if (!jsonRes) return fail("原版 json 解析失败: " + jsonRes.error());
    JValue json = std::move(*jsonRes);

    const std::string dirName = baseVersion + "+" + std::string(loader);
    if (const JValue* mc = prof.find("mainClass"); mc && mc->isString())
        json.set("mainClass", *mc);
    json.set("id", JValue::stringV(dirName));

    JValue libs = JValue::arrayV();
    if (const JValue* vl = json.find("libraries"); vl && vl->isArray())
        for (const JValue& x : vl->array()) libs.push(x);

    std::vector<mc264::dl::Task> tasks;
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

            tasks.push_back(mc264::dl::Task{url, l.librariesDir / path, "", 0644, path});
        }
    }
    json.set("libraries", libs);

    // 写入版本目录
    const fs::path dir = l.versionsDir / dirName;
    if (auto r = fsx::makeDirs(dir); !r) return r;
    if (auto r = fsx::writeText(dir / (dirName + ".json"), mc264::jsonDump(json)); !r) return r;

    if (note) note("下载加载器依赖 " + std::to_string(tasks.size()) + " 个");
    const auto run = mc264::dl::runTasks(tasks, "", 8, 180, true);
    if (!run.failures.empty())
        return fail("有 " + std::to_string(run.failures.size()) + " 个依赖下载失败，例如 " +
                    run.failures.front());

    c.version = baseVersion;
    c.profile = std::string(loader);
    c.fabric = (loader == "fabric");
    return {};
}

// 从已安装的 <游戏版本>+<加载器>/<id>.json 里读出加载器版本（找不到就返回空）
inline std::string installedLoaderVersion(const Layout& l, const std::string& gameVersion,
                                          const std::string& loader) {
    std::string dirName = gameVersion;
    if (dirName.find('+') == std::string::npos) dirName += "+" + loader;
    auto text = fsx::readText(l.versionJson(dirName));
    if (!text || text->empty()) return {};
    auto jr = mc264::parseJson(*text);
    if (!jr) return {};
    const JValue& j = *jr;
    std::string prefix = "net.fabricmc:fabric-loader:";
    if (loader == "quilt") prefix = "org.quiltmc:quilt-loader:";
    else if (loader == "neoforge") prefix = "net.neoforged:neoforge:";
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

struct JavaVersion {
    int major = 0;
    std::string version;
};

// 跑 `<java> -version` 抓版本号；失败返回 nullopt（调用方按 major=0 / valid=false 处理）
[[nodiscard]] inline std::optional<JavaVersion> captureJavaVersion(const fs::path& java) {
#ifdef _WIN32
    auto ran = mc264::proc::run({fsx::toUtf8(java), "-version"}, 15);
    if (!ran.error.empty() || ran.timedOut) return std::nullopt;
    const std::string all = std::move(ran.output);
#else
    int fds[2];
    if (::pipe(fds) != 0) return std::nullopt;
    std::vector<std::string> a = {fsx::toUtf8(java), "-version"};
    std::vector<char*> av;
    for (auto& s : a) av.push_back(s.data());
    av.push_back(nullptr);
    pid_t pid = ::fork();
    if (pid < 0) { ::close(fds[0]); ::close(fds[1]); return std::nullopt; }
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
#endif

    JavaVersion out;
    out.version = all.substr(0, all.find('\n'));
    // 解析 "openjdk version \"25.0.1\"" / "java version \"1.8.0_412\""
    const std::size_t q = all.find('"');
    if (q != std::string::npos) {
        const std::size_t e = all.find('"', q + 1);
        if (e != std::string::npos) {
            std::string v = all.substr(q + 1, e - q - 1);
            out.version = v;
            const std::size_t dot = v.find('.');
            std::string first = dot == std::string::npos ? v : v.substr(0, dot);
            if (first == "1" && dot != std::string::npos) {
                const std::size_t d2 = v.find('.', dot + 1);
                first = d2 == std::string::npos ? v.substr(dot + 1) : v.substr(dot + 1, d2 - dot - 1);
            }
            out.major = std::atoi(first.c_str());
            return out;
        }
    }
    return out;   // 抓到了输出但没解析出版本号：major = 0
}

inline std::vector<JavaInfo> findJava(const Layout& l, const Config& c) {
    std::vector<fs::path> candidates;
    if (!c.javaPath.empty()) candidates.push_back(fsx::fromUtf8(c.javaPath));
    // Mojang 内嵌 JRE
    if (fsx::isDir(l.runtimeDir)) {
        std::error_code ec;
        for (fs::recursive_directory_iterator it(l.runtimeDir, ec), end; !ec && it != end; it.increment(ec)) {
            if (it->path().filename() == javaBinaryName() && it->path().parent_path().filename() == "bin")
                candidates.push_back(it->path());
        }
    }
    // PrismLauncher 托管的 Java：<数据目录>/java/<运行时>/bin/java
    std::vector<fs::path> prismJavaRoots;
    {
        const fs::path home = fsx::fromUtf8(fsx::home());
#ifdef _WIN32
        for (const char* key : {"APPDATA", "LOCALAPPDATA"}) {
            const std::string base = fsx::env(key);
            if (!base.empty()) prismJavaRoots.push_back(fsx::fromUtf8(base) / "PrismLauncher" / "java");
        }
#else
        const std::string xdg = fsx::env("XDG_DATA_HOME");
        prismJavaRoots.push_back((xdg.empty() ? home / ".local" / "share" : fsx::fromUtf8(xdg)) / "PrismLauncher" / "java");
        prismJavaRoots.push_back(home / ".var" / "app" / "org.prismlauncher.PrismLauncher" / "data" / "PrismLauncher" / "java");
#endif
        for (const auto& root : prismJavaRoots) {
            std::error_code ec;
            if (!fsx::isDir(root)) continue;
            for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
                if (it->path().filename() == javaBinaryName() && it->path().parent_path().filename() == "bin")
                    candidates.push_back(it->path());
            }
        }
    }
    const std::string jh = fsx::env("JAVA_HOME");
    if (!jh.empty()) candidates.push_back(fsx::fromUtf8(jh) / "bin" / javaBinaryName());
    const std::string path = fsx::env("PATH");
    const char pathSep =
#ifdef _WIN32
        ';';
#else
        ':';
#endif
    size_t st = 0;
    while (st < path.size()) {
        const size_t e = path.find(pathSep, st);
        const std::string dir = path.substr(st, e == std::string::npos ? e : e - st);
        if (!dir.empty()) candidates.push_back(fsx::fromUtf8(dir) / javaBinaryName());
        if (e == std::string::npos) break;
        st = e + 1;
    }
#ifdef _WIN32
    // 常见系统级 JDK 安装位置；Mojang JRE、JAVA_HOME 与 PATH 已在上面覆盖。
    auto addVendorDirs = [&](const fs::path& base) {
        std::error_code ec;
        if (!fsx::isDir(base)) return;
        for (fs::directory_iterator it(base, ec), end; !ec && it != end; it.increment(ec))
            if (it->is_directory(ec)) candidates.push_back(it->path() / "bin" / javaBinaryName());
    };
    for (const char* key : {"ProgramFiles", "ProgramFiles(x86)", "LOCALAPPDATA"}) {
        const std::string base = fsx::env(key);
        if (base.empty()) continue;
        for (const char* vendor : {"Java", "Eclipse Adoptium", "Microsoft", "Amazon Corretto", "BellSoft"})
            addVendorDirs(fsx::fromUtf8(base) / vendor);
    }
#else
    if (fsx::isDir("/usr/lib/jvm")) {
        std::error_code ec;
        for (fs::directory_iterator it("/usr/lib/jvm", ec), end; !ec && it != end; it.increment(ec))
            if (it->is_directory()) candidates.push_back(it->path() / "bin/java");
    }
    candidates.push_back("/usr/bin/java");
#endif

    std::vector<JavaInfo> out;
    std::vector<std::string> seen;
    for (const auto& p : candidates) {
        std::error_code ec;
        fs::path abs = fs::weakly_canonical(p, ec);
        if (ec || !fsx::isFile(p)) continue;
        std::string key = fsx::toUtf8(abs);
#ifdef _WIN32
        key = toLower(key);
#endif
        if (std::find(seen.begin(), seen.end(), key) != seen.end()) continue;
        seen.push_back(key);
        JavaInfo ji;
        ji.path = p;
        if (auto jv = captureJavaVersion(p)) {
            ji.major = jv->major;
            ji.version = jv->version;
        }
        ji.valid = ji.major > 0 && fsx::isExecutable(p);
        const std::string ps = fsx::toUtf8(p);
        if (!c.javaPath.empty() && ps == c.javaPath) ji.source = "配置指定";
        else if (ps.find(fsx::toUtf8(l.runtimeDir)) != std::string::npos) ji.source = "Mojang JRE";
        else if (std::any_of(prismJavaRoots.begin(), prismJavaRoots.end(), [&](const fs::path& r) {
                     const std::string rs = fsx::toUtf8(r);
                     return !rs.empty() && ps.rfind(rs, 0) == 0;
                 })) ji.source = "PrismLauncher";
        else if (!jh.empty() && ps.rfind(fsx::toUtf8(fsx::fromUtf8(jh)), 0) == 0) ji.source = "JAVA_HOME";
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
    if (const fs::path pd = prismInstanceDir(version); !pd.empty()) {
        if (auto pi = prismInstance(version))
            return pi->javaMajor > 0 ? pi->javaMajor : javaMajorForVersionName(pi->mcVersion);
    }
    const int guess = javaMajorForVersionName(version);
    auto text = fsx::readText(l.versionJson(version));
    if (!text) return guess;
    auto jr = mc264::parseJson(*text);
    if (!jr) return guess;
    const JValue* jv = jr->find("javaVersion");
    const JValue* jm = jv ? jv->find("majorVersion") : nullptr;
    return jm ? static_cast<int>(jm->number(guess)) : guess;
}

// -------------------------------------------------------------- version ----
// rules 求值：libraries 和 arguments 共用（os.name / os.arch / features 一律不满足）
inline bool rulesAllow(const JValue* rules, const std::string& arch) {
    if (!rules || !rules->isArray() || rules->array().empty()) return true;
    bool allowed = false;
    for (const JValue& r : rules->array()) {
        bool match = true;
        const JValue* os = r.find("os");
        if (os && os->isObject()) {
            const JValue* n = os->find("name");
            const std::string name = n ? n->str() : "";
            if (!name.empty()) {
                bool nameMatches = name == hostOsName() || name == "unknown";
#ifndef _WIN32
                nameMatches = nameMatches || name == "unix";
#endif
                if (!nameMatches) match = false;
            }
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

inline bool libAllowed(const JValue& lib, const std::string& arch) {
    return rulesAllow(lib.find("rules"), arch);
}

// 版本 json 的 arguments.jvm / arguments.game：元素可以是字符串，也可以是
// { "rules": [...], "value": "x" | ["x","y"] }。Forge / NeoForge 的启动参数都在这里。
inline std::vector<std::string> versionArguments(const JValue& versionJson, std::string_view key,
                                               const std::string& arch) {
    std::vector<std::string> out;
    const JValue* args = versionJson.find("arguments");
    const JValue* arr = args ? args->find(key) : nullptr;
    if (!arr || !arr->isArray()) return out;
    for (const JValue& e : arr->array()) {
        if (e.isString()) { out.push_back(e.str()); continue; }
        if (!e.isObject() || !rulesAllow(e.find("rules"), arch)) continue;
        const JValue* v = e.find("value");
        if (!v) continue;
        if (v->isString()) out.push_back(v->str());
        else if (v->isArray())
            for (const JValue& x : v->array()) if (x.isString()) out.push_back(x.str());
    }
    return out;
}

inline void replaceAll(std::string& s, std::string_view from, std::string_view to) {
    if (from.empty()) return;
    std::size_t pos = 0;
    while ((pos = s.find(from, pos)) != std::string::npos) {
        s.replace(pos, from.size(), to);
        pos += to.size();
    }
}

// 展开 ${xxx} 占位符；不认识的保持原样（宁可报错也不悄悄变成空参数）
inline std::string expandLaunchArg(std::string s, const std::map<std::string, std::string>& vars) {
    for (const auto& [k, v] : vars) replaceAll(s, "${" + k + "}", v);
    return s;
}

struct VersionMeta {
    JValue json = JValue::objectV();
    std::string mainClass, assetIndex, id;
    int javaMajor = 0;
    std::vector<std::string> classpath;
    std::vector<fs::path> nativeJars;
    std::string error;
    bool ok() const { return error.empty(); }

    // PrismLauncher 实例专用：共享库/资源目录、组件合并出的参数与待补下载文件
    bool isPrism = false;
    fs::path librariesDir, assetsDir;
    std::vector<std::string> extraJvmArgs;
    std::vector<std::string> gameArgs;
    bool useMetaGameArgs = false;
    std::vector<mc264::dl::Task> missingTasks;
};

// 按 Prism 组件 model 合并 mmc-pack.json 里各 meta/<uid>/<version>.json（按 order 升序叠加）
inline VersionMeta loadPrismVersion(const Config& c, const PrismInstanceInfo& pi) {
    VersionMeta m;
    m.isPrism = true;
    m.id = pi.mcVersion;
    m.javaMajor = pi.javaMajor > 0 ? pi.javaMajor : javaMajorForVersionName(pi.mcVersion);
    m.assetIndex = pi.assetIndex;
    m.librariesDir = pi.librariesDir;
    m.assetsDir = pi.assetsDir;

    struct Comp { int order = 0; size_t index = 0; std::string uid; JValue json; };
    std::vector<Comp> comps;
    if (auto packText = fsx::readText(pi.dir / "mmc-pack.json")) {
        if (auto pack = mc264::parseJson(*packText)) {
            const JValue* arr = pack->find("components");
            if (arr && arr->isArray()) {
                size_t idx = 0;
                for (const JValue& item : arr->array()) {
                    const std::string uid = item.find("uid") ? item.find("uid")->str() : "";
                    const std::string ver = item.find("version") ? item.find("version")->str() : "";
                    ++idx;
                    if (uid.empty() || ver.empty()) continue;
                    const fs::path mp = pi.librariesDir.parent_path() / "meta" / fsx::fromUtf8(uid) / fsx::fromUtf8(ver + ".json");
                    auto mt = fsx::readText(mp);
                    if (!mt) { m.error = "缺少 Prism 组件 meta: " + uid + "/" + ver; return m; }
                    auto mj = mc264::parseJson(*mt);
                    if (!mj) { m.error = "Prism 组件 meta 解析失败: " + uid + "/" + ver; return m; }
                    Comp comp;
                    comp.order = static_cast<int>(mj->find("order") ? mj->find("order")->number(0) : 0);
                    comp.index = idx;
                    comp.uid = uid;
                    comp.json = std::move(*mj);
                    comps.push_back(std::move(comp));
                }
            }
        }
    }
    if (comps.empty()) { m.error = "Prism 实例没有可加载的组件: " + pi.id; return m; }
    std::stable_sort(comps.begin(), comps.end(), [](const Comp& a, const Comp& b) { return a.order < b.order; });

    std::vector<JValue> libs;
    std::vector<std::string> libNames;
    auto upsertLib = [&](const JValue& lib) {
        const std::string name = lib.find("name") ? lib.find("name")->str() : "";
        if (name.empty()) return;
        for (size_t i = 0; i < libNames.size(); ++i)
            if (libNames[i] == name) { libs[i] = lib; return; }
        libNames.push_back(name);
        libs.push_back(lib);
    };
    auto removeLib = [&](const JValue& entry) {
        const std::string name = entry.isString() ? entry.str()
            : (entry.find("name") ? entry.find("name")->str() : "");
        std::erase_if(libs, [&](const JValue& lib) {
            return (lib.find("name") ? lib.find("name")->str() : "") == name;
        });
        std::erase(libNames, name);
    };

    std::string mcArgs;
    fs::path installerJar;
    auto addArtifactTask = [&](const JValue& entry, std::vector<mc264::dl::Task>& sink, fs::path* foundPath) {
        const std::string name = entry.find("name") ? entry.find("name")->str() : "";
        const JValue* dl = entry.find("downloads");
        const JValue* art = dl && dl->isObject() ? dl->find("artifact") : nullptr;
        const JValue* ap = art && art->isObject() ? art->find("path") : nullptr;
        const fs::path rel = mavenLocalRel(name, ap ? ap->str() : "");
        if (rel.empty()) return;
        const fs::path dest = pi.librariesDir / rel;
        if (foundPath) *foundPath = dest;
        if (fsx::isFile(dest)) return;
        std::string url;
        const JValue* u = art && art->isObject() ? art->find("url") : nullptr;
        if (u && u->isString()) url = u->str();
        if (url.empty()) {
            const JValue* base = entry.find("url");
            if (base && base->isString()) {
                url = base->str();
                if (!url.empty() && url.back() != '/') url += '/';
                url += fsx::toUtf8(rel);
            }
        }
        if (url.empty()) return;
        const JValue* s = art && art->isObject() ? art->find("sha1") : nullptr;
        sink.push_back(mc264::dl::Task{url, dest, s ? s->str() : "", 0644, name});
    };

    fs::path mainJar;
    for (const Comp& comp : comps) {
        const JValue& j = comp.json;
        for (const char* key : {"libraries", "+libraries"}) {
            if (const JValue* la = j.find(key); la && la->isArray())
                for (const JValue& lib : la->array()) upsertLib(lib);
        }
        if (const JValue* lm = j.find("-libraries"); lm && lm->isArray())
            for (const JValue& entry : lm->array()) removeLib(entry);
        if (const JValue* mc = j.find("mainClass"); mc && mc->isString() && !mc->str().empty())
            m.mainClass = mc->str();
        if (const JValue* ai = j.find("assetIndex")) {
            if (ai->isObject()) {
                const JValue* aid = ai->find("id");
                if (aid) m.assetIndex = aid->str();
            } else if (!ai->str().empty()) m.assetIndex = ai->str();
        }
        if (const JValue* ja = j.find("+jvmArgs"); ja && ja->isArray())
            for (const JValue& a : ja->array()) if (a.isString()) m.extraJvmArgs.push_back(a.str());
        if (const JValue* ma = j.find("minecraftArguments"); ma && ma->isString() && !ma->str().empty())
            mcArgs = ma->str();
        if (const JValue* mj = j.find("mainJar"); mj && mj->isObject()) {
            addArtifactTask(*mj, m.missingTasks, &mainJar);
        }
        if (const JValue* mf = j.find("mavenFiles"); mf && mf->isArray()) {
            for (const JValue& entry : mf->array()) {
                const std::string name = entry.find("name") ? entry.find("name")->str() : "";
                if (name.ends_with(":installer")) {
                    fs::path tmp;
                    addArtifactTask(entry, m.missingTasks, &tmp);
                    if (!tmp.empty()) installerJar = tmp;
                }
            }
        }
    }

    if (m.assetIndex.empty()) m.assetIndex = pi.assetIndex;
    if (m.mainClass.empty()) { m.error = "Prism 组件合并后缺少 mainClass: " + pi.id; return m; }

    for (const JValue& lib : libs) {
        if (!libAllowed(lib, c.arch)) continue;
        const std::string name = lib.find("name") ? lib.find("name")->str() : "";
        const fs::path rel = mavenLocalRel(name);
        if (rel.empty()) continue;
        const fs::path dest = pi.librariesDir / rel;
        std::string artifact = name;
        size_t colon = name.find(':');
        if (colon != std::string::npos) artifact = name.substr(colon + 1, name.find(':', colon + 1) - colon - 1);
        const bool isNative = artifact.find("-natives-") != std::string::npos;
        if (isNative) m.nativeJars.push_back(dest);
        else m.classpath.push_back(fsx::toUtf8(dest));

        if (!fsx::isFile(dest)) {
            // 复用上面的 URL 推导补齐缺失库（不进 mainJar 分支重复加）
            addArtifactTask(lib, m.missingTasks, nullptr);
        }
    }
    if (!mainJar.empty()) m.classpath.push_back(fsx::toUtf8(mainJar));

    if (m.mainClass.find("forgewrapper") != std::string::npos) {
        m.extraJvmArgs.push_back("-Dforgewrapper.librariesDir=" + fsx::toUtf8(pi.librariesDir));
        if (!mainJar.empty()) m.extraJvmArgs.push_back("-Dforgewrapper.minecraft=" + fsx::toUtf8(mainJar));
        if (!installerJar.empty()) m.extraJvmArgs.push_back("-Dforgewrapper.installer=" + fsx::toUtf8(installerJar));
    }

    // minecraftArguments 先按空白分词再展开占位符，避免路径带空格被拆成多个参数
    std::istringstream in(mcArgs);
    std::string tok;
    while (in >> tok) m.gameArgs.push_back(tok);
    m.useMetaGameArgs = !m.gameArgs.empty();

    // 按目标路径去重（mainJar / mavenFiles / libraries 可能重复记录同一文件）
    std::vector<mc264::dl::Task> deduped;
    std::vector<std::string> seenDest;
    for (auto& t : m.missingTasks) {
        const std::string key = fsx::toUtf8(t.dest);
        if (std::find(seenDest.begin(), seenDest.end(), key) != seenDest.end()) continue;
        seenDest.push_back(key);
        deduped.push_back(std::move(t));
    }
    m.missingTasks = std::move(deduped);
    return m;
}

inline VersionMeta loadVersion(const Layout& l, const Config& c) {
    if (const fs::path pd = prismInstanceDir(c.version); !pd.empty()) {
        if (auto pi = prismInstance(c.version)) return loadPrismVersion(c, *pi);
        VersionMeta err;
        err.error = "无法读取 Prism 实例配置: " + c.version;
        return err;
    }
    VersionMeta m;
    const std::string vid = effectiveVersionId(l, c);
    fs::path vj = l.versionJson(vid);
    auto textRes = fsx::readText(vj);
    if (!textRes) { m.error = "缺少版本 json: " + fsx::toUtf8(vj); return m; }
    auto parsed = mc264::parseJson(*textRes);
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
    const std::vector<std::string> keys = nativeClassifiers(c.arch);
    if (libs && libs->isArray()) {
        for (const JValue& lib : libs->array()) {
            if (!libAllowed(lib, c.arch)) continue;
            const JValue* d = lib.find("downloads");
            if (!d || !d->isObject()) continue;
            const JValue* art = d->find("artifact");
            if (art && art->isObject()) {
                const JValue* path = art->find("path");
                if (path && !path->str().empty())
                    m.classpath.push_back(fsx::toUtf8(l.librariesDir / path->str()));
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
            m.classpath.push_back(fsx::toUtf8(ownJar));
        } else {
            const fs::path parentJar = l.versionJar(c.version);
            if (!fs::exists(parentJar, jec)) {
                m.error = "缺少客户端 jar: " + fsx::toUtf8(parentJar) + "（先下载 " + c.version + "）";
                return m;
            }
            m.classpath.push_back(fsx::toUtf8(parentJar));
        }
    } else {
        m.classpath.push_back(fsx::toUtf8(ownJar));
    }
    return m;
}

// ------------------------------------------------------------- NeoForge ----
// maven 根：官方 / bmclapi 镜像（bmclapi 的 /maven/ 同时镜像 neoforged 与 forge）
inline std::string neoForgeMaven(const std::string& mirror) {
    if (mirror == "bmclapi") return "https://bmclapi2.bangbang93.com/maven/";
    return "https://maven.neoforged.net/releases/";
}

// NeoForge 版本号 = 去掉前导 1 的 MC 版本 + 补丁号：
// 1.21 → 21.0.x   1.21.1 → 21.1.x   1.20.4 → 20.4.x   26.3 → 26.3.x
inline std::string neoForgeVersionPrefix(const std::string& mcVersion) {
    std::vector<int> parts;
    std::size_t i = 0;
    while (i < mcVersion.size()) {
        while (i < mcVersion.size() && !std::isdigit(static_cast<unsigned char>(mcVersion[i]))) ++i;
        int v = 0;
        bool any = false;
        while (i < mcVersion.size() && std::isdigit(static_cast<unsigned char>(mcVersion[i]))) {
            v = v * 10 + (mcVersion[i] - '0');
            ++i;
            any = true;
        }
        if (any) parts.push_back(v);
    }
    if (parts.empty()) return {};
    const std::size_t start = (parts[0] == 1 && parts.size() > 1) ? 1 : 0;
    const int a = parts[start];
    const int b = (start + 1 < parts.size()) ? parts[start + 1] : 0;
    return std::to_string(a) + "." + std::to_string(b) + ".";
}

// 版本号比较：每段先比数字前缀，再比后缀（26.3.0.119 > 26.3.0.9 > 26.3.0.9-beta）
inline int compareVersions(const std::string& a, const std::string& b) {
    auto split = [](const std::string& s) {
        std::vector<std::string> out;
        std::size_t start = 0;
        while (true) {
            const auto dot = s.find('.', start);
            out.push_back(s.substr(start, dot == std::string::npos ? std::string::npos : dot - start));
            if (dot == std::string::npos) break;
            start = dot + 1;
        }
        return out;
    };
    auto seg = [](const std::string& s, long long& num, std::string& rest) {
        std::size_t i = 0;
        num = 0;
        while (i < s.size() && std::isdigit(static_cast<unsigned char>(s[i]))) {
            num = num * 10 + (s[i] - '0');
            ++i;
        }
        rest = s.substr(i);
    };
    const std::vector<std::string> pa = split(a), pb = split(b);
    const std::size_t n = std::max(pa.size(), pb.size());
    for (std::size_t i = 0; i < n; ++i) {
        long long xa = 0, xb = 0;
        std::string ra, rb;
        seg(i < pa.size() ? pa[i] : "0", xa, ra);
        seg(i < pb.size() ? pb[i] : "0", xb, rb);
        if (xa != xb) return xa < xb ? -1 : 1;
        // 同样的数字：没有后缀（正式版）排在 -beta / -alpha 后面
        if (ra != rb) {
            if (ra.empty()) return 1;
            if (rb.empty()) return -1;
            return ra < rb ? -1 : 1;
        }
    }
    return 0;
}

// NeoForge 版本清单：maven-metadata.xml 里按 MC 版本前缀过滤，新的在前
[[nodiscard]] inline Result<std::vector<std::string>> neoForgeVersions(
    const std::string& mcVersion, const std::string& mirror, const fs::path& cacheDir) {
    const std::string url = neoForgeMaven(mirror) + "net/neoforged/neoforge/maven-metadata.xml";
    auto text = mc264::dl::fetchText(url, mirror, cacheDir, 45);
    if (!text) return fail("获取 NeoForge 版本清单失败: " + text.error());
    std::vector<std::string> all;
    const std::string open = "<version>", close = "</version>";
    for (std::size_t p = 0; (p = text->find(open, p)) != std::string::npos;) {
        p += open.size();
        const auto e = text->find(close, p);
        if (e == std::string::npos) break;
        all.push_back(text->substr(p, e - p));
        p = e + close.size();
    }
    const std::string prefix = neoForgeVersionPrefix(mcVersion);
    std::vector<std::string> out;
    for (auto& v : all)
        if (v.starts_with(prefix)) out.push_back(std::move(v));
    if (out.empty())
        return fail("NeoForge 还没有适配 " + mcVersion + " 的版本（找的是 " + prefix + "*）");
    std::sort(out.begin(), out.end(), [](const std::string& a, const std::string& b) {
        return compareVersions(a, b) > 0;
    });
    return out;
}

// 安装 NeoForge：不再跑 Java 安装器 —— 安装器 jar 里就带 version.json，
// 直接读出来和原版 json 合并（id = <mc>+neoforge，保留原版的 assetIndex / client jar），
// 所有库交给自己的下载器（走镜像、SHA1 校验）。
// 跑一个外部工具（java -jar ...），把 stdout/stderr 按行交给 onLine；超时直接杀。
[[nodiscard]] inline Status runToolCaptured(const std::vector<std::string>& args,
                                            const std::function<void(const std::string&)>& onLine,
                                            int timeoutSec) {
    if (args.empty()) return fail("空命令");
#ifdef _WIN32
    auto ran = mc264::proc::run(args, timeoutSec);
    if (onLine) {
        std::istringstream lines(ran.output);
        std::string line;
        while (std::getline(lines, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (!line.empty()) onLine(line);
        }
    }
    if (ran.timedOut) return fail("命令超时: " + args.front());
    if (!ran.error.empty()) return fail(ran.error);
    if (ran.exitCode != 0)
        return fail("命令失败（exit " + std::to_string(ran.exitCode) + "）: " + args.front());
    return {};
#else
    int fds[2];
    if (::pipe(fds) != 0) return fail("pipe 失败");
    const pid_t pid = ::fork();
    if (pid < 0) {
        ::close(fds[0]);
        ::close(fds[1]);
        return fail("fork 失败");
    }
    if (pid == 0) {
        ::dup2(fds[1], STDOUT_FILENO);
        ::dup2(fds[1], STDERR_FILENO);
        ::close(fds[0]);
        ::close(fds[1]);
        std::vector<char*> av;
        av.reserve(args.size() + 1);
        for (const auto& a : args) av.push_back(const_cast<char*>(a.c_str()));
        av.push_back(nullptr);
        ::execvp(av[0], av.data());
        ::_exit(127);
    }
    ::close(fds[1]);

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(std::max(1, timeoutSec));
    std::string pending;
    std::array<char, 4096> chunk{};
    bool timedOut = false;
    for (;;) {
        fd_set set;
        FD_ZERO(&set);
        FD_SET(fds[0], &set);
        timeval tv{0, 200000};
        const int sel = ::select(fds[0] + 1, &set, nullptr, nullptr, &tv);
        if (sel > 0) {
            const ssize_t n = ::read(fds[0], chunk.data(), chunk.size());
            if (n <= 0) break;
            pending.append(chunk.data(), static_cast<std::size_t>(n));
            std::size_t pos = 0;
            while (true) {
                const auto eol = pending.find('\n', pos);
                if (eol == std::string::npos) break;
                std::string line = pending.substr(pos, eol - pos);
                if (!line.empty() && line.back() == '\r') line.pop_back();
                if (onLine && !line.empty()) onLine(line);
                pos = eol + 1;
            }
            pending.erase(0, pos);
        }
        if (std::chrono::steady_clock::now() > deadline) {
            timedOut = true;
            ::kill(pid, SIGKILL);
            break;
        }
    }
    ::close(fds[0]);
    if (onLine && !pending.empty()) onLine(pending);

    int st = 0;
    while (::waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    if (timedOut) return fail("命令超时: " + args.front());
    if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) {
        const int code = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
        return fail("命令失败（exit " + std::to_string(code) + "）: " + args.front());
    }
    return {};
#endif
}

// FML 靠客户端 jar 的 MANIFEST 里 Minecraft-Dists / Minecraft-Dist 判断它能不能当客户端用；
// NeoForge 的 installertools 生成 patched jar 时不写这两个属性，这里补上（整包重写）。
[[nodiscard]] inline Status addMinecraftDistAttributes(const fs::path& jar, std::string_view dist) {
    {
        // 已经补过就跳过（重装/校验时别每次重写 39MB 的 jar）
        mc264::zip::Archive probe;
        if (auto r = probe.openFile(jar); r) {
            for (const auto& e : probe.entries())
                if (e.name == "META-INF/MANIFEST.MF") {
                    if (auto data = probe.read(e)) {
                        const std::string body(reinterpret_cast<const char*>(data->data()), data->size());
                        if (body.find("Minecraft-Dists:") != std::string::npos) return {};
                    }
                    break;
                }
        }
    }
    mc264::zip::Archive ar;
    if (auto r = ar.openFile(jar); !r) return fail("打开 " + fsx::toUtf8(jar) + " 失败: " + r.error());
    fs::path tmp = jar;
    tmp += ".rewrite";
    mc264::zip::Writer w;
    if (auto r = w.open(tmp); !r) return r;

    bool seenManifest = false;
    for (const auto& e : ar.entries()) {
        auto data = ar.read(e);
        if (!data) return fail("读 " + e.name + " 失败: " + data.error());
        std::string body(reinterpret_cast<const char*>(data->data()), data->size());
        if (e.name == "META-INF/MANIFEST.MF") {
            seenManifest = true;
            if (body.find("Minecraft-Dists:") == std::string::npos) {
                const std::string add = "Minecraft-Dists: " + std::string(dist) + "\r\n" +
                                        "Minecraft-Dist: " + std::string(dist) + "\r\n";
                const auto sep = body.find("\r\n\r\n");
                if (sep != std::string::npos) body.insert(sep + 2, add);
                else {
                    if (!body.empty() && !body.ends_with("\r\n")) body += "\r\n";
                    body += add;
                }
            }
        }
#ifdef MC264_WITH_ZLIB
        const auto raw = std::span<const std::uint8_t>(
            reinterpret_cast<const std::uint8_t*>(body.data()), body.size());
        if (auto r = w.addBytesDeflate(e.name, raw, e.unixMode); !r) return r;
#else
        if (auto r = w.addBytes(e.name, body, e.unixMode); !r) return r;
#endif
    }
    ar.close();
    if (!seenManifest) return fail("jar 里没有 META-INF/MANIFEST.MF: " + fsx::toUtf8(jar));
    if (auto r = w.finish(); !r) return r;
    std::error_code ec;
    fs::rename(tmp, jar, ec);
    if (ec) {
        fs::remove(tmp, ec);
        return fail("替换 patched jar 失败: " + fsx::toUtf8(jar));
    }
    return {};
}

// 安装 NeoForge：不跑图形安装器，但也不只是读 version.json ——
// NeoForge 需要一个 patched 客户端 jar（FML 靠它的 Minecraft-Dists 属性 + NeoForge 类判定客户端），
// 这个 jar 由安装器里的 installertools 生成。流程：
//   安装器 jar → version.json（主类 / arguments / 库）+ install_profile.json（installertools 与 universal）
//   → 跑 installertools PROCESS_MINECRAFT_JAR 生成 patched jar → 补 manifest
//   → 合并出 <mc>+neoforge 的版本 json → 自己的下载器按镜像下所有库。
[[nodiscard]] inline Result<fs::path> installNeoForge(
    const Layout& l, Config& c, std::string_view mcVersion, std::string_view neoVersion,
    const std::function<void(const std::string&)>& note = {}) {
    const std::string mc(mcVersion), ver(neoVersion);
    const fs::path vanillaPath = l.versionJson(mc);
    if (!fsx::isFile(vanillaPath)) return fail("先下载原版 " + mc + "（NeoForge 要用它的 json 作基底）");
    auto vanillaText = fsx::readText(vanillaPath);
    if (!vanillaText) return fail(vanillaText.error());
    auto vanillaRes = mc264::parseJson(*vanillaText);
    if (!vanillaRes) return fail("原版 json 解析失败: " + vanillaRes.error());

    const fs::path cache = l.configDir / "cache";
    if (auto r = fsx::makeDirs(cache); !r) return fail(r.error());
    const fs::path installer = cache / ("neoforge-" + ver + "-installer.jar");
    if (!fsx::isFile(installer)) {
        const std::string url = neoForgeMaven(c.mirror) + "net/neoforged/neoforge/" + ver +
                                "/neoforge-" + ver + "-installer.jar";
        if (note) note("下载 NeoForge 安装器 " + ver);
        auto one = mc264::dl::fetchOne({url, installer, "", 0644, "neoforge-installer.jar"}, c.mirror, 300, false);
        if (!one) return fail("下载 NeoForge 安装器失败: " + one.error().message);
    }

    // 1) 从安装器里取 version.json / install_profile.json / client.lzma
    mc264::zip::Archive ar;
    if (auto r = ar.openFile(installer); !r) return fail("打不开 NeoForge 安装器: " + r.error());
    auto readEntry = [&](std::string_view name) -> Result<std::string> {
        for (const auto& e : ar.entries())
            if (e.name == name) {
                auto data = ar.read(e);
                if (!data) return fail("读取 " + std::string(name) + " 失败: " + data.error());
                return std::string(reinterpret_cast<const char*>(data->data()), data->size());
            }
        return fail("安装器里没有 " + std::string(name));
    };
    auto versionText = readEntry("version.json");
    if (!versionText) return fail(versionText.error());
    auto profileText = readEntry("install_profile.json");
    if (!profileText) return fail(profileText.error());
    auto lzmaRes = [&]() -> Result<std::vector<std::uint8_t>> {
        for (const auto& e : ar.entries())
            if (e.name == "data/client.lzma") return ar.read(e);
        return fail("安装器里没有 data/client.lzma");
    }();
    if (!lzmaRes) return fail(lzmaRes.error());
    const fs::path lzma = cache / ("neoforge-" + ver + "-client.lzma");
    {
        std::ofstream out(lzma, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(lzmaRes->data()),
                  static_cast<std::streamsize>(lzmaRes->size()));
        if (!out) return fail("写 client.lzma 失败: " + fsx::toUtf8(lzma));
    }
    ar.close();

    auto profRes = mc264::parseJson(*versionText);
    if (!profRes) return fail("NeoForge version.json 解析失败: " + profRes.error());
    const JValue& prof = *profRes;
    auto ipRes = mc264::parseJson(*profileText);
    if (!ipRes) return fail("NeoForge install_profile.json 解析失败: " + ipRes.error());
    const JValue& ip = *ipRes;

    // 2) install_profile 里的 installertools / universal
    const JValue* toolLib = nullptr;
    const JValue* universalLib = nullptr;
    if (const JValue* libs = ip.find("libraries"); libs && libs->isArray())
        for (const JValue& lib : libs->array()) {
            const JValue* nm = lib.find("name");
            if (!nm || !nm->isString()) continue;
            if (nm->str().starts_with("net.neoforged.installertools:")) toolLib = &lib;
            if (nm->str().starts_with("net.neoforged:neoforge:")) universalLib = &lib;
        }
    if (!toolLib) return fail("install_profile 里没有 installertools");

    auto libDest = [&](const JValue& lib) -> Result<fs::path> {
        const JValue* d = lib.find("downloads");
        const JValue* art = d ? d->find("artifact") : nullptr;
        const JValue* path = art ? art->find("path") : nullptr;
        if (!path || !path->isString() || path->str().empty()) return fail("库缺少 artifact path");
        return l.librariesDir / path->str();
    };
    auto ensureLib = [&](const JValue& lib, const char* what) -> Status {
        auto dest = libDest(lib);
        if (!dest) return fail(dest.error());
        if (fsx::isFile(*dest)) return {};
        const JValue* d = lib.find("downloads");
        const JValue* art = d ? d->find("artifact") : nullptr;
        const JValue* url = art ? art->find("url") : nullptr;
        const JValue* sha = art ? art->find("sha1") : nullptr;
        if (!url || !url->isString()) return fail(std::string("库缺少下载地址: ") + what);
        if (note) note(std::string("下载 ") + what);
        auto one = mc264::dl::fetchOne({url->str(), *dest, sha ? sha->str() : "", 0644, what}, c.mirror, 300, false);
        if (!one) return fail(std::string("下载 ") + what + " 失败: " + one.error().message);
        return {};
    };
    if (auto r = ensureLib(*toolLib, "installertools"); !r) return fail(r.error());
    auto toolPath = libDest(*toolLib);
    if (!toolPath) return fail(toolPath.error());

    // 3) 需要 Java 来跑 installertools
    JavaInfo java;
    if (!c.javaPath.empty() && fsx::isFile(fsx::fromUtf8(c.javaPath))) {
        java.path = fsx::fromUtf8(c.javaPath);
        java.valid = true;
        if (auto v = captureJavaVersion(java.path)) {
            java.major = v->major;
            java.version = v->version;
        }
    } else {
        for (const auto& j : findJava(l, c))
            if (j.valid) { java = j; break; }
    }
    const int need = requiredJavaMajor(l, mc);
    if (!java.valid || java.major < need)
        return fail("安装 NeoForge 需要 Java >= " + std::to_string(need) +
                    "（要跑 installertools 生成客户端 jar），当前没有达标的运行时");

    // 4) 生成 patched 客户端 jar 并补 Minecraft-Dists
    const std::string patchedCoord = "net.neoforged:minecraft-client-patched:" + ver;
    const std::string patchedRel = mavenPath(patchedCoord);
    if (patchedRel.empty()) return fail("拼不出 patched jar 的 maven 路径");
    const fs::path patched = l.librariesDir / patchedRel;
    if (auto r = fsx::makeDirs(patched.parent_path()); !r) return fail(r.error());
    if (note) note("生成 NeoForge patched 客户端 jar（installertools）");
    const std::vector<std::string> toolArgs = {
        fsx::toUtf8(java.path), "-jar", fsx::toUtf8(*toolPath),
        "--task", "PROCESS_MINECRAFT_JAR", "--no-mod-manifest",
        "--input", fsx::toUtf8(l.versionJar(mc)),
        "--output", fsx::toUtf8(patched),
        "--extract-libraries-to", fsx::toUtf8(l.librariesDir) + "/",
        "--apply-patches", fsx::toUtf8(lzma),
    };
    if (auto r = runToolCaptured(toolArgs, note ? note : std::function<void(const std::string&)>{}, 300); !r)
        return fail("生成 patched 客户端失败: " + r.error());
    if (!fsx::isFile(patched)) return fail("installertools 没有产出 " + fsx::toUtf8(patched));
    if (auto r = addMinecraftDistAttributes(patched, "client"); !r)
        return fail("给 patched jar 补 Minecraft-Dists 失败: " + r.error());

    // 5) 合并版本 json：原版为底 + NeoForge 的 mainClass/arguments/库 + patched + universal
    JValue out = *vanillaRes;
    out.set("id", JValue::stringV(mc + "+neoforge"));
    if (const JValue* mcMain = prof.find("mainClass"); mcMain && mcMain->isString())
        out.set("mainClass", *mcMain);
    if (const JValue* args = prof.find("arguments"); args && args->isObject())
        out.set("arguments", *args);

    JValue libs = JValue::arrayV();
    std::set<std::string> seen;
    auto pushLibs = [&](const JValue& list) {
        if (!list.isArray()) return;
        for (const JValue& lib : list.array()) {
            if (!libAllowed(lib, c.arch)) continue;
            const JValue* nm = lib.find("name");
            if (nm && nm->isString() && !seen.insert(nm->str()).second) continue;
            libs.push(lib);
        }
    };
    if (const JValue* neoLibs = prof.find("libraries")) pushLibs(*neoLibs);
    if (universalLib) {
        JValue one = JValue::arrayV();
        one.push(*universalLib);
        pushLibs(one);
    }
    {
        // patched 是本机生成的，没有下载地址；只提供 path 供 classpath 用
        JValue entry = JValue::objectV();
        entry.set("name", JValue::stringV(patchedCoord));
        JValue art = JValue::objectV();
        art.set("path", JValue::stringV(patchedRel));
        art.set("url", JValue::stringV(""));
        art.set("sha1", JValue::stringV(""));
        art.set("size", JValue::numberV(0));
        JValue dl = JValue::objectV();
        dl.set("artifact", std::move(art));
        entry.set("downloads", std::move(dl));
        libs.push(std::move(entry));
    }
    if (const JValue* baseLibs = out.find("libraries")) pushLibs(*baseLibs);
    out.set("libraries", libs);  // 后面还要按 libs 建下载任务，别 move

    const std::string dirName = mc + "+neoforge";
    const fs::path dir = l.versionsDir / dirName;
    if (auto r = fsx::makeDirs(dir); !r) return fail(r.error());
    const fs::path target = dir / (dirName + ".json");
    if (auto r = fsx::writeText(target, mc264::jsonDump(out)); !r) return fail(r.error());

    // 6) 加载器的库不归 downloadAll 管（它只按原版 json 下 jar/libraries/assets/runtime），
    //    这里和 installLoader 一样自己下；已存在的按 SHA1 跳过。
    std::vector<mc264::dl::Task> tasks;
    for (const JValue& lib : libs.array()) {
        const JValue* d = lib.find("downloads");
        const JValue* art = d ? d->find("artifact") : nullptr;
        if (!art) continue;
        const JValue* path = art->find("path");
        const JValue* url = art->find("url");
        const JValue* sha = art->find("sha1");
        if (!path || !url || path->str().empty() || url->str().empty()) continue;
        tasks.push_back({url->str(), l.librariesDir / path->str(), sha ? sha->str() : "", 0644,
                         path->str()});
    }
    if (note) note("下载 NeoForge 依赖 " + std::to_string(tasks.size()) + " 个");
    const auto run = mc264::dl::runTasks(tasks, c.mirror, 8, 300, true);
    if (!run.failures.empty())
        return fail("有 " + std::to_string(run.failures.size()) +
                    " 个 NeoForge 依赖下载失败，例如 " + run.failures.front());

    c.version = mc;
    c.profile = "neoforge";
    c.fabric = false;
    if (note) note("NeoForge " + ver + " 已写入 " + fsx::toUtf8(target.filename()));
    return target;
}

// 从已安装的 <游戏版本>+<加载器>/<id>.json 里读出加载器版本（找不到就返回空）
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

    std::string machine = detectArch();
#ifndef _WIN32
    struct utsname u{};
    if (uname(&u) == 0) machine = u.machine;
#endif
    add("系统架构", c.arch == detectArch(), machine + " / 目标 " + c.arch);

    const int mem = systemMemoryMb();
    add("物理内存", mem >= 2048, mem ? std::to_string(mem) + " MB" : "无法读取系统物理内存");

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
    add("客户端 jar", fsx::isFile(jar), fsx::toUtf8(jar));
    fs::path idx2 = l.assetsDir / "indexes" / ((vm.ok() ? vm.assetIndex : c.version) + ".json");
    add("资源索引", fsx::isFile(idx2), fsx::toUtf8(idx2));

    size_t missing = 0;
    for (const auto& p : vm.classpath) if (!fsx::isFile(fsx::fromUtf8(p))) ++missing;
    add("依赖库", vm.ok() && missing == 0,
        vm.ok() ? "共 " + std::to_string(vm.classpath.size()) + " 项，缺失 " + std::to_string(missing)
                : "版本 json 未就绪");

    bool nativesOk = !vm.nativeJars.empty();
    for (const auto& p : vm.nativeJars) if (!fsx::isFile(p)) nativesOk = false;
    add(std::string(hostOsName()) + " natives", nativesOk,
        vm.nativeJars.empty() ? "版本 json 里没有当前平台的 natives classifier"
                              : std::to_string(vm.nativeJars.size()) + " 个 natives jar");

#ifdef _WIN32
    wchar_t systemDir[MAX_PATH]{};
    const bool gl = GetSystemDirectoryW(systemDir, MAX_PATH) > 0 &&
                    fsx::isFile(fs::path(systemDir) / "opengl32.dll");
    add("图形/音频", gl, gl ? "Windows OpenGL 与系统音频后端可用" : "找不到系统 opengl32.dll");
#else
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
#endif

    if (checkNetwork) {
        const std::string url = "https://piston-meta.mojang.com/mc/game/version_manifest_v2.json";
#ifdef _WIN32
        const fs::path probe = l.configDir / "cache" / "network-probe.json";
        auto fetched = mc264::dl::curlGet(url, probe, 8);
        std::error_code ec;
        fs::remove(probe, ec);
        add("官方下载源", fetched.has_value(), fetched ? "连接成功" : fetched.error().message);
#else
        std::vector<std::string> a = {"curl", "-sS", "-o", "/dev/null", "-w", "%{http_code}",
                                      "--max-time", "8", url};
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
#endif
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

[[nodiscard]] inline Status extractNatives(std::span<const fs::path> jars, const fs::path& dir) {
    if (auto r = fsx::makeDirs(dir); !r) return r;
    for (const auto& jar : jars) {
        if (!fsx::isFile(jar)) continue;
        mc264::zip::Archive ar;
        if (!ar.openFile(jar)) continue;   // 打不开的 jar 跳过（natives 不是必需件）
        for (const auto& e : ar.entries()) {
            const std::string& name = e.name;
            const std::size_t slash = name.find_last_of('/');
            const std::string base = slash == std::string::npos ? name : name.substr(slash + 1);
#ifdef _WIN32
            if (!base.ends_with(".dll")) continue;
#elif defined(__APPLE__)
            if (base.find(".dylib") == std::string::npos && !base.ends_with(".jnilib")) continue;
#else
            if (base.find(".so") == std::string::npos) continue;
#endif
            auto data = ar.read(e);
            if (!data) continue;
            const fs::path out = dir / base;
            std::ofstream f(out, std::ios::binary);
            if (f) f.write(reinterpret_cast<const char*>(data->data()),
                           static_cast<std::streamsize>(data->size()));
            fsx::setMode(out, 0755);
        }
    }
    return {};
}

inline LaunchPlan buildLaunchPlan(const Layout& l, const Config& c, const JavaInfo& java) {
    LaunchPlan p;
    p.workDir = l.gameDir;
    if (!java.valid) { p.error = "没有可用的 Java 运行时"; return p; }
    VersionMeta vm = loadVersion(l, c);
    if (!vm.ok()) { p.error = vm.error; return p; }
    if (!vm.missingTasks.empty()) {
        const auto out = mc264::dl::runTasks(vm.missingTasks, c.mirror, 8, 300, true);
        if (out.failed > 0) {
            p.error = "Prism 缺失依赖下载失败 " + std::to_string(out.failed) + " 项: " +
                      (out.failures.empty() ? std::string{} : out.failures.front());
            return p;
        }
    }
    if (auto r = l.ensure(); !r) { p.error = "无法创建运行目录: " + r.error(); return p; }
    fs::path natives = l.nativesDir / effectiveVersionId(l, c);
    if (auto r = extractNatives(vm.nativeJars, natives); !r) { p.error = r.error(); return p; }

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
        if (!p.classpath.empty()) p.classpath += classpathSeparator();
        p.classpath += s;
    }
    p.mainClass = vm.mainClass;
    p.argv.push_back(fsx::toUtf8(java.path));
    if (!c.autoMemory) {  // 自动模式下不传 -Xmx/-Xms，让 JVM 按物理内存自己定
        if (c.minMemoryMb > 0) p.argv.push_back(c.xmsString());
        p.argv.push_back(c.xmxString());
    }
    for (const auto& a : c.extraJvmArgs) p.argv.push_back(a);
    for (const auto& a : vm.extraJvmArgs) p.argv.push_back(a);

    const fs::path libDir = vm.librariesDir.empty() ? l.librariesDir : vm.librariesDir;
    const fs::path assetDir = vm.assetsDir.empty() ? l.assetsDir : vm.assetsDir;
    // Forge / NeoForge 的 version json 自带 arguments.jvm / game（占位符按官方约定展开）
    const std::map<std::string, std::string> vars = {
        {"classpath", p.classpath},
        {"classpath_separator", std::string(1, classpathSeparator())},
        {"library_directory", fsx::toUtf8(libDir)},
        {"version_name", vm.id},
        {"game_directory", fsx::toUtf8(isolated)},
        {"assets_root", fsx::toUtf8(assetDir)},
        {"assets_index_name", vm.assetIndex},
        {"auth_player_name", c.username.empty() ? "Player" : c.username},
        {"auth_uuid", "00000000-0000-0000-0000-000000000000"},
        {"auth_access_token", "0"},
        {"auth_session", "0"},
        {"user_type", "legacy"},
        {"version_type", "release"},
        {"launcher_name", "mc264"},
        {"launcher_version", "26.3"},
        {"user_properties", "{}"},
        {"game_assets", fsx::toUtf8(assetDir / "virtual" / "legacy")},
        {"resolution_width", "854"},
        {"resolution_height", "480"},
    };
    for (const auto& a : versionArguments(vm.json, "jvm", c.arch))
        p.argv.push_back(expandLaunchArg(a, vars));

    const std::string nativePath = fsx::toUtf8(natives);
    p.argv.push_back("-Djava.library.path=" + nativePath);
    p.argv.push_back("-Dorg.lwjgl.librarypath=" + nativePath);
    p.argv.push_back("-Djna.tmpdir=" + nativePath);
    p.argv.push_back("-Dio.netty.native.workdir=" + nativePath);
    p.argv.push_back("-cp");
    p.argv.push_back(p.classpath);
    p.argv.push_back(vm.mainClass);
    if (vm.useMetaGameArgs) {
        for (const auto& a : vm.gameArgs) p.argv.push_back(expandLaunchArg(a, vars));
        return p;
    }
    p.argv.insert(p.argv.end(), {
        "--username", c.username.empty() ? "Player" : c.username,
        "--version", vm.id,
        "--gameDir", fsx::toUtf8(isolated),
        "--assetsDir", fsx::toUtf8(assetDir),
        "--assetIndex", vm.assetIndex,
        "--language", c.language.empty() ? detectSystemLanguage() : c.language,
        "--accessToken", "0",
        "--userType", "legacy",
        "--versionType", "release",
    });
    for (const auto& a : versionArguments(vm.json, "game", c.arch))
        p.argv.push_back(expandLaunchArg(a, vars));
    return p;
}

// ------------------------------------------------------------ 本地版本 ----
inline std::vector<std::string> availableVersions(const Layout& l) {
    std::vector<std::string> out;
    if (!fsx::isDir(l.versionsDir)) return out;
    std::error_code ec;
    for (fs::directory_iterator it(l.versionsDir, ec), end; !ec && it != end; it.increment(ec)) {
        if (!it->is_directory()) continue;
        std::string name = fsx::toUtf8(it->path().filename());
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

[[nodiscard]] inline Result<std::vector<std::string>> onlineVersions(std::string_view mirror,
                                                                    const fs::path& cacheDir,
                                                                    bool snapshots,
                                                                    std::size_t limit) {
    auto text = mc264::dl::fetchText("https://piston-meta.mojang.com/mc/game/version_manifest_v2.json",
                                     std::string(mirror), cacheDir, 30);
    if (!text) return fail(text.error());
    auto jr = mc264::parseJson(*text);
    if (!jr) return fail(jr.error());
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
    if (out.empty()) return fail("版本清单里没有可用版本");
    return out;
}

[[nodiscard]] inline Result<std::string> latestSnapshot(std::string_view mirror,
                                                       const fs::path& cacheDir) {
    auto text = mc264::dl::fetchText("https://piston-meta.mojang.com/mc/game/version_manifest_v2.json",
                                     std::string(mirror), cacheDir, 30);
    if (!text) return fail(text.error());
    auto jr = mc264::parseJson(*text);
    if (!jr) return fail(jr.error());
    const JValue* latest = jr->find("latest");
    const JValue* snap = latest ? latest->find("snapshot") : nullptr;
    if (!snap || !snap->isString()) return fail("版本清单里没有 latest.snapshot");
    return snap->str();
}

// 版本/资源清单只下载一次；解析失败就把错误原样带出。
[[nodiscard]] inline Result<JValue> fetchManifest(std::string_view mirror, const fs::path& cache,
                                                  std::stop_token stop = {}) {
    auto text = mc264::dl::fetchText("https://piston-meta.mojang.com/mc/game/version_manifest_v2.json",
                                     std::string(mirror), cache, 60, stop);
    if (!text) return fail(text.error());
    return mc264::parseJson(*text);
}

inline std::string baseGameVersion(std::string v) {
    if (!prismInstanceDir(v).empty()) {
        if (auto pi = prismInstance(v)) return pi->mcVersion;
    }
    if (const auto plus = v.find('+'); plus != std::string::npos) v.resize(plus);
    return v;
}

inline DownloadResult downloadAll(const Layout& l, const Config& c,
                                  const ProgressFn& onProgress,
                                  const DownloadOptions& opt = {},
                                  std::stop_token stop = {}) {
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

    auto isCancelled = [&] { return cancelHit || stop.stop_requested(); };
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
    auto run = [&](const char* stage, std::vector<mc264::dl::Task>& tasks,
                   bool onlyMissing) -> size_t {
        if (tasks.empty()) return 0;
        auto cb = [&](const mc264::dl::TaskProgress& p) {
            if (p.note == "cached") cached.fetch_add(1);
            else if (p.ok) downloaded.fetch_add(1);
            if (onProgress) onProgress({stage, p.label, p.note, p.done, p.total, p.ok});
        };
        const auto outcome = mc264::dl::runTasks(tasks, c.mirror, jobs, 300, onlyMissing, cb, stop);
        if (outcome.cancelled || isCancelled()) cancelHit = true;
        failed.fetch_add(outcome.failed);
        return outcome.failed;
    };

    // 任务构造：install 与 verify 共用，避免两套路径规则漂移。
    auto addJar = [&](std::vector<mc264::dl::Task>& tasks, const JValue& vj,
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
    auto addLibraries = [&](std::vector<mc264::dl::Task>& tasks, const JValue& vj,
                            bool include) {
        if (!include) return;
        const std::vector<std::string> keys = nativeClassifiers(c.arch);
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
    auto addAssets = [&](std::vector<mc264::dl::Task>& tasks, const JValue& idx,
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
        auto vjRes = mc264::parseJson(*vtextRes);
        if (!vjRes) { result.error = "版本 json 解析失败: " + vjRes.error(); return finish(); }
        JValue vj = std::move(*vjRes);
        const JValue* aid = vj.find("assetIndex");
        const std::string assetId = aid && aid->find("id") ? aid->find("id")->str() : wanted;
        const fs::path idxPath = l.assetsDir / "indexes" / (assetId + ".json");

        std::vector<mc264::dl::Task> baseTasks;
        addJar(baseTasks, vj, wanted, want("jar"));
        addLibraries(baseTasks, vj, want("libraries"));
        if (want("assets") && aid) {
            const JValue* u = aid->find("url");
            const JValue* s = aid->find("sha1");
            if (u) baseTasks.push_back({u->str(), idxPath, s ? s->str() : "",
                                        0644, assetId + ".json"});
        }
        auto verifyPhase = [&](const char* stage, std::vector<mc264::dl::Task>& tasks) {
            if (tasks.empty()) return;
            auto pr = mc264::dl::probeTasks(tasks, jobs, stop,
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
            auto idxParsed = mc264::parseJson(*idxRes);
            if (!idxParsed) { result.error = "asset index 解析失败: " + idxParsed.error(); return finish(); }
            JValue idx = std::move(*idxParsed);
            std::vector<mc264::dl::Task> objects;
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
    auto manifestRes = fetchManifest(c.mirror, cache, stop);
    if (!manifestRes) {
        if (stop.stop_requested()) cancelHit = true;
        result.error = "版本清单下载失败: " + manifestRes.error();
        return finish();
    }
    const JValue& manifest = *manifestRes;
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
    std::vector<mc264::dl::Task> metaTasks;
    metaTasks.push_back({vurl->str(), l.versionJson(wanted), vsha ? vsha->str() : "",
                         0644, wanted + ".json"});
    if (run("version", metaTasks, true) > 0 || cancelHit) {
        if (!cancelHit) result.error = "版本 json 下载失败";
        return finish();
    }

    auto vtextRes = fsx::readText(l.versionJson(wanted));
    if (!vtextRes) { result.error = "版本 json 读取失败: " + vtextRes.error(); return finish(); }
    auto vjRes = mc264::parseJson(*vtextRes);
    if (!vjRes) { result.error = "版本 json 解析失败: " + vjRes.error(); return finish(); }
    JValue vj = std::move(*vjRes);
    const JValue* aid = vj.find("assetIndex");
    const std::string assetId = aid && aid->find("id") ? aid->find("id")->str() : wanted;
    emit("version", "已解析版本 " + wanted + " / assetIndex " + assetId, true, "");

    // 2) 客户端 jar + libraries（含 natives-linux）
    std::vector<mc264::dl::Task> libTasks;
    addJar(libTasks, vj, wanted, want("jar"));
    addLibraries(libTasks, vj, want("libraries"));
    run("libraries", libTasks, true);
    if (cancelHit) return finish();

    // 3) asset index + 资源对象
    if (want("assets") && aid) {
        const JValue* iu = aid->find("url");
        const JValue* ish = aid->find("sha1");
        fs::path idxPath = l.assetsDir / "indexes" / (assetId + ".json");
        std::vector<mc264::dl::Task> idxTasks;
        if (iu) idxTasks.push_back({iu->str(), idxPath, ish ? ish->str() : "",
                                    0644, assetId + ".json"});
        if (run("asset-index", idxTasks, true) > 0 || cancelHit) {
            if (!cancelHit) result.error = "asset index 下载失败";
            return finish();
        }
        auto idxRes = fsx::readText(idxPath);
        if (!idxRes) { result.error = "asset index 解析失败: " + idxRes.error(); return finish(); }
        auto idxParsed = mc264::parseJson(*idxRes);
        if (!idxParsed) { result.error = "asset index 解析失败: " + idxParsed.error(); return finish(); }
        JValue idx = std::move(*idxParsed);
        std::vector<mc264::dl::Task> tasks;
        addAssets(tasks, idx, opt.limit);
        run("assets", tasks, true);
        if (cancelHit) return finish();
    }

    // 4) Mojang 官方 Java 运行时
    // 平台键以 all.json 实际内容为准（2026-12 实测）：
    //   gamecore / linux / linux-i386 / mac-os / mac-os-arm64 /
    //   windows-arm64 / windows-x64 / windows-x86
    // 所以：arm64 的 Linux 没有官方运行时（跳过，用系统 Java）；
    //       macOS 是 mac-os-arm64 / mac-os —— 原来写死 "linux" 会让 mac 永远装不上 JRE。
    std::string rtKey;
#if defined(_WIN32)
    rtKey = c.arch == "aarch64" ? "windows-arm64" : "windows-x64";
#elif defined(__APPLE__)
    rtKey = c.arch == "aarch64" ? "mac-os-arm64" : "mac-os";
#else
    rtKey = c.arch == "aarch64" ? "" : "linux";
#endif
    if (want("runtime") && !rtKey.empty()) {
        auto rtText = mc264::dl::fetchText(
            "https://launchermeta.mojang.com/v1/products/java-runtime/"
            "2ec0cc96c44e5a76b9c8b7c39df7210883d12871/all.json", c.mirror, cache, 60, stop);
        if (!rtText) {
            if (stop.stop_requested()) cancelHit = true;
            result.error = "JRE 清单下载失败: " + rtText.error();
            return finish();
        }
        auto rtRes = mc264::parseJson(*rtText);
        if (!rtRes) { result.error = "JRE 清单解析失败: " + rtRes.error(); return finish(); }
        JValue rt = std::move(*rtRes);
        const JValue* jv = vj.find("javaVersion");
        const JValue* cmpName = jv ? jv->find("component") : nullptr;
        const std::string component = cmpName ? cmpName->str() : "java-runtime-epsilon";
        const JValue* plat = rt.find(rtKey);
        const JValue* cmp = plat ? plat->find(component) : nullptr;
        const JValue* first = (cmp && cmp->isArray() && !cmp->array().empty())
            ? &cmp->array()[0] : nullptr;
        const JValue* mf = first ? first->find("manifest") : nullptr;
        const JValue* murl = mf ? mf->find("url") : nullptr;
        if (!murl) { result.error = "找不到 " + component + " 的运行时清单"; return finish(); }
        auto mfText = mc264::dl::fetchText(murl->str(), c.mirror, cache, 60, stop);
        if (!mfText) {
            if (stop.stop_requested()) cancelHit = true;
            result.error = "运行时文件清单下载失败: " + mfText.error();
            return finish();
        }
        auto filesRes = mc264::parseJson(*mfText);
        if (!filesRes) { result.error = "运行时文件清单解析失败: " + filesRes.error(); return finish(); }
        JValue files = std::move(*filesRes);
        const JValue* fobj = files.find("files");
        fs::path rtRoot = l.runtimeDir / component;
        std::vector<mc264::dl::Task> tasks;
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
        fs::path java = rtRoot / "bin" / javaBinaryName();
        if (fsx::isFile(java)) fsx::setMode(java, 0755);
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
        e.name = fsx::toUtf8(e.path.filename());
        if (!e.isDir && e.path.extension() == ".disabled") {
            e.enabled = false;
            e.name = fsx::toUtf8(e.path.stem());
        }
        if (!e.isDir) e.size = static_cast<uint64_t>(fs::file_size(e.path, ec));
        out.push_back(std::move(e));
    }
    std::sort(out.begin(), out.end(),
              [](const LocalEntry& a, const LocalEntry& b) { return a.name < b.name; });
    return out;
}

// 启用/禁用：filename <-> filename.disabled
[[nodiscard]] inline Status setEntryEnabled(const fs::path& p, bool on) {
    const bool isDisabled = p.extension() == ".disabled";
    if (on && !isDisabled) return {};
    if (!on && isDisabled) return {};
    fs::path target = p;
    if (on) {
        const std::string name = fsx::toUtf8(p.filename());
        target = p.parent_path() / fsx::fromUtf8(
            name.substr(0, name.size() - std::string(".disabled").size()));
    } else {
        target += ".disabled";
    }
    std::error_code ec;
    fs::rename(p, target, ec);
    if (ec) return fail("重命名失败: " + ec.message());
    return {};
}

// 启动日志：<noteDir>/launch-<标签>-<YYYYmmdd-HHMMSS>.log
[[nodiscard]] inline Result<fs::path> newLogPath(const fs::path& noteDir, std::string_view tag) {
    if (auto r = fsx::makeDirs(noteDir); !r) return fail(r.error());
    std::string safe;
    for (char c : tag) safe.push_back((std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '-' || c == '_') ? c : '-');
    if (safe.empty()) safe = "mc264";
    std::time_t t = std::time(nullptr);
    std::tm tmv{};
    (void)fsx::localTime(t, tmv);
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
    (void)fsx::localTime(t, tmv);
    char buf[32];
    std::strftime(buf, sizeof buf, "%Y%m%d-%H%M%S", &tmv);
    return buf;
}

inline bool pathInside(const fs::path& child, const fs::path& parent) {
    return mc264::safe::isUnder(mc264::safe::normalize(child), mc264::safe::normalize(parent));
}

// 挪进回收站；成功返回落点（trash/<时间戳>/data/<名字>）
[[nodiscard]] inline Result<fs::path> moveToTrash(const fs::path& src, const fs::path& root) {
    std::error_code ec;
    if (src.empty() || src.filename().empty()) return fail("路径不合法");
    if (!fs::exists(src, ec)) return fail("目标不存在");
    if (pathInside(src, root)) return fail("源路径已经在回收站里");
    if (auto r = fsx::makeDirs(root); !r) return fail(r.error());

    const std::string stamp = trashStamp();
    fs::path dir = root / stamp;
    for (int i = 2; fs::exists(dir, ec); ++i) dir = root / (stamp + "-" + std::to_string(i));
    if (auto r = fsx::makeDirs(dir / "data"); !r) return fail(r.error());
    {
        std::ofstream o(dir / "origin.txt");
        o << fsx::toUtf8(fs::absolute(src).parent_path()) << "\n";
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
            std::error_code ign;
            fs::remove_all(dir, ign);
            return fail("移动到回收站失败: " + ec2.message());
        }
        std::error_code ign;
        fs::remove_all(src, ign);
    }
    return target;
}

inline std::vector<TrashItem> listTrash(const fs::path& root) {
    std::vector<TrashItem> out;
    std::error_code ec;
    if (!fs::is_directory(root, ec)) return out;
    for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
        if (!it->is_directory(ec)) continue;
        TrashItem t;
        t.dir = it->path();
        t.when = fsx::toUtf8(t.dir.filename());
        std::error_code ec2;
        const fs::directory_iterator dit(t.dir / "data", ec2), dend;
        if (!ec2 && dit != dend) t.payload = dit->path();
        if (t.payload.empty()) continue;   // 目录被手工改坏就跳过，不删它
        t.name = fsx::toUtf8(t.payload.filename());
        t.isDir = fs::is_directory(t.payload, ec2);
        t.size = t.isDir ? fsx::dirSize(t.payload) : fsx::fileSize(t.payload);
        std::string origin;
        if (auto r = fsx::readText(t.dir / "origin.txt"); r) origin = std::move(*r);
        while (!origin.empty() && (origin.back() == '\n' || origin.back() == '\r')) origin.pop_back();
        if (!origin.empty()) t.origin = fsx::fromUtf8(origin);
        t.original = t.origin.empty() ? t.payload : t.origin / t.name;
        out.push_back(std::move(t));
    }
    std::sort(out.begin(), out.end(),
              [](const TrashItem& a, const TrashItem& b) { return a.when > b.when; });
    return out;
}

// 恢复：目标已存在就加 " (2)" 后缀，绝不覆盖
[[nodiscard]] inline Status restoreTrash(const TrashItem& item) {
    std::error_code ec;
    if (!fs::exists(item.payload, ec)) return fail("回收站里找不到这个文件");
    const fs::path destDir = item.origin.empty() ? item.payload.parent_path() : item.origin;
    if (auto r = fsx::makeDirs(destDir); !r) return fail(r.error());
    fs::path dest = destDir / item.name;
    for (int i = 2; fs::exists(dest, ec); ++i) {
        const std::string stem = fsx::toUtf8(item.payload.stem());
        const std::string ext = fsx::toUtf8(item.payload.extension());
        dest = destDir / (stem + " (" + std::to_string(i) + ")" + ext);
    }
    fs::rename(item.payload, dest, ec);
    if (ec) {
        std::error_code ec2;
        if (item.isDir)
            fs::copy(item.payload, dest, fs::copy_options::recursive | fs::copy_options::copy_symlinks, ec2);
        else
            fs::copy_file(item.payload, dest, fs::copy_options::overwrite_existing, ec2);
        if (ec2) return fail("恢复失败: " + ec2.message());
        std::error_code ign;
        fs::remove_all(item.payload, ign);
    }
    std::error_code ign;
    fs::remove_all(item.dir, ign);
    return {};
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

[[nodiscard]] inline Result<fs::path> collectCrashReport(const Layout& l, std::string_view versionTag,
                                                        const fs::path& launchLog, int exitCode) {
    const fs::path noteDir = l.gameDir / "note";
    if (auto r = fsx::makeDirs(noteDir); !r) return fail(r.error());

    std::time_t t = std::time(nullptr);
    std::tm tmv{};
    (void)fsx::localTime(t, tmv);
    char when[32];
    std::strftime(when, sizeof when, "%Y-%m-%d %H:%M:%S", &tmv);

#ifdef _WIN32
    const std::string sys = "Windows " + detectArch();
#else
    struct utsname u{};
    const std::string sys = uname(&u) == 0
                                ? std::string(u.sysname) + " " + u.release + " " + u.machine
                                : "(未知)";
#endif

    std::ostringstream out;
    out << "mc264 崩溃摘要\n"
        << "时间   : " << when << "\n"
        << "版本   : " << versionTag << "\n"
        << "退出码 : " << exitCode << "\n"
        << "系统   : " << sys << "\n"
        << "游戏目录: " << fsx::toUtf8(l.gameDir) << "\n";

    auto addFile = [&out](const fs::path& p, const char* title) {
        std::error_code ec;
        if (p.empty() || !fs::is_regular_file(p, ec)) return;
        auto textRes = fsx::readText(p);
        if (!textRes) return;
        const std::string& text = *textRes;
        const std::string tail = tailLines(text, 200);
        out << "\n===== " << title << ": " << fsx::toUtf8(p);
        if (tail.size() < text.size()) out << "（只保留最后 200 行）";
        out << " =====\n" << tail << "\n";
    };

    const fs::path vdir = l.versionDir(std::string(versionTag));
    addFile(launchLog, "本次启动日志");
    addFile(vdir / "logs" / "latest.log", "游戏日志");
    for (const fs::path& dir : {vdir, l.gameDir, l.gameDir / "logs"}) {
        std::error_code ec;
        for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
            if (fsx::toUtf8(it->path().filename()).rfind("hs_err", 0) == 0) addFile(it->path(), "JVM 崩溃日志");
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
    if (safe.empty()) safe = "mc264";
    char stamp[32];
    std::strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", &tmv);
    const fs::path outPath = noteDir / ("crash-" + safe + "-" + stamp + ".txt");
    {
        std::ofstream o(outPath);
        if (!o) return fail("写不了 " + fsx::toUtf8(outPath));
        o << out.str();
    }

    // 只留最近 10 份，别让 note/ 越堆越大
    std::vector<fs::path> reports;
    std::error_code ec;
    for (fs::directory_iterator it(noteDir, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = fsx::toUtf8(it->path().filename());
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
[[nodiscard]] inline Status applyGameLanguage(const fs::path& isolated, std::string_view lang) {
    if (lang.empty()) return fail("语言为空");
    if (auto r = fsx::makeDirs(isolated); !r) return fail(r.error());
    const fs::path f = isolated / "options.txt";
    std::vector<std::string> lines;
    std::error_code ec;
    if (fs::is_regular_file(f, ec)) {
        std::ifstream in(f);
        if (!in) return fail("读不了 " + fsx::toUtf8(f));
        std::string line;
        while (std::getline(in, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            lines.push_back(line);
        }
    }
    bool replaced = false;
    for (auto& l : lines) {
        if (l.rfind("lang:", 0) == 0) { l = "lang:" + std::string(lang); replaced = true; }
    }
    if (!replaced) lines.push_back("lang:" + std::string(lang));
    std::ofstream out(f, std::ios::trunc);
    if (!out) return fail("写不了 " + fsx::toUtf8(f));
    for (const auto& l : lines) out << l << '\n';

    return {};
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

// 找色板的顺序：MC264_PALETTE 覆盖 → nyxuri 缓存 → noctalia 缓存 → noctalia 配置目录
inline std::vector<std::string> paletteCandidates() {
    std::vector<std::string> out;
    const std::string forced = fsx::env("MC264_PALETTE");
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

} // namespace mc264::core
