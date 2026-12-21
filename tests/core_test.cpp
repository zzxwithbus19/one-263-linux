// core_test.cpp -- launcher_core.hpp 的离线单测（不依赖 Qt、不联网）
#include "launcher_core.hpp"
#include "modrinth.hpp"

#include <chrono>
#include <cstdlib>

#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <span>
#include <string>
#include <sys/stat.h>

namespace fs = std::filesystem;
using namespace mc264::core;

// 标准基线自检：用特性宏判断，不写死 __cplusplus 数值（Clang 23 只给 202400L）
static_assert(__cplusplus > 202302L, "需要 C++26 草案以上");
#if !defined(__cpp_lib_expected) || !defined(__cpp_lib_print) || !defined(__cpp_lib_jthread)
#  error "需要支持 <expected>/<print>/<stop_token> 的 C++26 标准库"
#endif

#ifdef _WIN32
static int setenv(const char* name, const char* value, int) { return ::_putenv_s(name, value); }
static int unsetenv(const char* name) { return ::_putenv_s(name, ""); }
#endif

static int passed = 0;
static void check(bool ok, const std::string& name) {
    if (ok) { std::cout << "  PASS " << name << "\n"; ++passed; }
    else { std::cout << "  FAIL " << name << "\n"; std::exit(1); }
}

static const char* kFakeVersion = R"({
  "id": "26.3",
  "mainClass": "net.minecraft.client.main.Main",
  "assetIndex": {"id": "34"},
  "javaVersion": {"majorVersion": 25},
  "libraries": [
    {"name": "mock:lib:1.0", "downloads": {"artifact": {"path": "mock/lib/1.0/lib-1.0.jar"}}},
    {"name": "mock:native:1.0",
     "downloads": {"classifiers": {
       "natives-linux": {"path": "mock/native/1.0/native-1.0-natives-linux.jar"},
       "natives-windows": {"path": "mock/native/1.0/native-1.0-natives-windows.jar"}
     }}},
    {"name": "mock:winonly:1.0", "rules": [{"action": "allow", "os": {"name": "windows"}}],
     "downloads": {"artifact": {"path": "mock/win/1.0/win-1.0.jar"}}}
  ],
  "downloads": {"client": {"url": "https://example.invalid/client.jar"}}
})";

int main() {
    fs::path root = fs::absolute("build/coretest");
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root, ec);
    const fs::path tmp = root / "tmp";
#ifdef _WIN32
    const fs::path systemCritical = fs::path(mc264::fsx::env("SystemRoot", "C:\\Windows"));
#else
    const fs::path systemCritical = "/etc";
#endif

    // 1) 布局与路径守卫
    Layout l = Layout::detect(root / "mc264-qt", "");
    check(l.appDir == root, "布局：应用目录 = 核心程序所在目录");
    check(l.gameDir == root / "minecraft", "布局：游戏目录在应用目录下");
    check(l.configDir == root / ".mc264", "布局：配置目录为 .mc264");
    std::string err;
    const auto ensured = l.ensure();
    if (!ensured) err = ensured.error();
    check(ensured.has_value(), "目录创建成功且通过路径守卫：" + err);
    check(fs::is_directory(l.versionsDir) && fs::is_directory(l.configDir), "子目录已建立");
#ifdef _WIN32
    const fs::path unicodeDir = root / mc264::fsx::fromUtf8("中文 目录");
    fs::create_directories(unicodeDir, ec);
    check(fs::is_directory(unicodeDir) && mc264::fsx::toUtf8(unicodeDir.filename()) == "中文 目录",
          "Windows：UTF-8 路径与宽字符文件系统往返一致");
    auto unixRule = mc264::parseJson(R"([{"action":"allow","os":{"name":"unix"}}])");
    check(unixRule && !rulesAllow(&*unixRule, "x86_64"),
          "Windows：unix 专属规则不会误放行");
#endif

    // 2) 配置往返
    Config c;
    c.version = "26.3"; c.username = "Steve"; c.memoryMb = 6144; c.minMemoryMb = 1024;
    c.mirror = "bmclapi"; c.fabric = true; c.jobs = 12;
    c.gameDir = (root / "gd").string();
    c.extraJvmArgs = {"-Dtest.flag=1"};
    c.components = {"jar", "assets"};
    const auto saved = c.save(l.configFile);
    if (!saved) err = saved.error();
    check(saved.has_value(), "配置保存：" + err);
    Config c2;
    const auto loaded = c2.load(l.configFile);
    if (!loaded) err = loaded.error();
    check(loaded.has_value(), "配置读取：" + err);
    check(c2.username == "Steve" && c2.memoryMb == 6144 && c2.minMemoryMb == 1024,
          "配置字段往返一致");
    check(c2.fabric && c2.jobs == 12 && c2.mirror == "bmclapi", "布尔与数值字段一致");
    check(c2.gameDir == c.gameDir, "游戏目录可持久化（实时保存靠它）");
    check(Config{}.jobs == 10, "并发线程默认 10");
    check(c2.components.size() == 2 && c2.extraJvmArgs.size() == 1, "数组字段一致");
    check(c2.xmxString() == "-Xmx6144M" && c2.xmsString() == "-Xms1024M", "Xmx/Xms 生成正确");
    {
        Config dc;
        dc.version = "26.3";
        dc.profile = "fabric";
        check(versionDirName(dc) == "26.3+fabric", "版本目录名自动追加加载器");
        dc.version = "26.3+fabric";
        check(versionDirName(dc) == "26.3+fabric", "完整目录名不再重复追加加载器");
    }

    // 3) 假版本 json
    fs::path vdir = l.versionDir("26.3");
    fs::create_directories(vdir, ec);
    { std::ofstream o(l.versionJson("26.3")); o << kFakeVersion; }
    Config vc; vc.arch = "x86_64";
    VersionMeta vm = loadVersion(l, vc);
    check(vm.ok(), "版本 json 解析：" + vm.error);
    check(vm.mainClass == "net.minecraft.client.main.Main" && vm.assetIndex == "34" && vm.javaMajor == 25,
          "主类 / assetIndex / Java 版本提取正确");
#ifdef _WIN32
    check(vm.classpath.size() == 3, "Windows：windows-only 库进入 classpath");
    bool hasWin = false;
    for (const auto& p : vm.classpath) if (p.find("win-1.0.jar") != std::string::npos) hasWin = true;
    check(hasWin, "Windows：classpath 含 windows 专属库");
    check(vm.nativeJars.size() == 1 && vm.nativeJars[0].string().find("natives-windows") != std::string::npos,
          "Windows：natives-windows classifier 已选中");
#else
    check(vm.classpath.size() == 2, "非 Windows：windows-only 库被 rules 过滤，classpath 2 项");
    bool hasWin = false;
    for (const auto& p : vm.classpath) if (p.find("win-1.0.jar") != std::string::npos) hasWin = true;
    check(!hasWin, "非 Windows：classpath 不含 windows 专属库");
    check(vm.nativeJars.size() == 1, "当前平台 natives classifier 已选中");
#endif

    // 4) 兼容性查验
    std::vector<JavaInfo> empty;
    auto items = compatibility(l, vc, empty, false);
    check(items.size() >= 9, "兼容性检查覆盖 9 项以上");
    bool pathOk = false, javaBad = false;
    for (const auto& it : items) {
        if (it.name == "路径安全" && it.ok) pathOk = true;
        if (it.name == "Java 运行时" && !it.ok) javaBad = true;
    }
    check(pathOk, "路径安全项通过");
    check(javaBad, "未提供 Java 时兼容性检查会报缺失");

    // 5) 启动命令拼装（假 java 仅作为参数，不真正执行）
#ifdef _WIN32
    const std::string fakeJava = "C:\\Java\\bin\\java.exe";
#else
    const std::string fakeJava = "/bin/echo";
#endif
    JavaInfo fake; fake.path = fakeJava; fake.major = 25; fake.valid = true; fake.version = "25.0.1";
    LaunchPlan plan = buildLaunchPlan(l, vc, fake);
    check(plan.ok(), "启动命令生成：" + plan.error);
    check(plan.argv[0] == fakeJava && plan.classpath.find(classpathSeparator()) != std::string::npos,
          "argv[0] 与当前平台 classpath 分隔符正确");
    bool hasXmx = false, hasCp = false, hasLibPath = false, hasUsername = false, hasMain = false;
    for (size_t i = 0; i < plan.argv.size(); ++i) {
        if (plan.argv[i] == "-Xmx4096M") hasXmx = true;
        if (plan.argv[i] == "-cp") hasCp = true;
        if (plan.argv[i].rfind("-Djava.library.path=", 0) == 0) hasLibPath = true;
        if (plan.argv[i] == "--username") hasUsername = true;
        if (plan.argv[i] == vm.mainClass) hasMain = true;
    }
    bool hasLang = false;
    std::string langVal;
    for (size_t i = 0; i + 1 < plan.argv.size(); ++i)
        if (plan.argv[i] == "--language") { hasLang = true; langVal = plan.argv[i + 1]; }
    check(hasLang && !langVal.empty(), "启动参数带 --language");
    check(!hasXmx && hasCp && hasLibPath && hasUsername && hasMain,
          "JVM 自动内存：默认不传 -Xmx");
    vc.autoMemory = false;
    LaunchPlan manual = buildLaunchPlan(l, vc, fake);
    bool manualXmx = false;
    for (const auto& a : manual.argv) if (a == "-Xmx4096M") manualXmx = true;
    check(manualXmx, "手动内存：-Xmx 按配置传入");
    vc.autoMemory = true;
    check(plan.workDir == l.versionsDir / "26.3", "版本隔离：工作目录 = versions/<版本>");
    check(std::filesystem::is_directory(plan.workDir / "mods"), "版本隔离：自动建 mods 目录");

    // 5.1) 系统语言 → Minecraft 语言代码
    ::setenv("LC_ALL", "zh_CN.UTF-8", 1);
    ::setenv("LANG", "zh_CN.UTF-8", 1);
    check(detectSystemLanguage() == "zh_cn", "系统语言 zh_CN → zh_cn");
    ::setenv("LC_ALL", "en_US.UTF-8", 1);
    check(detectSystemLanguage() == "en_us", "系统语言 en_US → en_us");
    ::setenv("LC_ALL", "de_DE.UTF-8", 1);
    check(detectSystemLanguage() == "de_de", "系统语言 de_DE → de_de");
    ::setenv("LC_ALL", "zh_TW.UTF-8", 1);
    check(detectSystemLanguage() == "zh_tw", "系统语言 zh_TW → zh_tw");
    ::setenv("LC_ALL", "C", 1);
    ::setenv("LANG", "C", 1);
    check(detectSystemLanguage() == "en_us", "系统语言 C/POSIX → 退回 en_us");
    ::unsetenv("LC_ALL");
    ::unsetenv("LANG");

    // 6) 本地版本列表
    auto vers = availableVersions(l);
    check(vers.size() == 1 && vers[0] == "26.3", "本地版本列表扫描正确");

    // 6.1) Modrinth 响应解析（离线，用固定 JSON）
    const std::string searchJson = R"({"hits":[
        {"project_id":"AABBCC","slug":"sodium","title":"Sodium","author":"jellysquid3",
         "description":"现代渲染优化","downloads":12345678},
        {"project_id":"DDEEFF","slug":"lithium","title":"Lithium","author":"jellysquid3",
         "description":"服务端/客户端逻辑优化","downloads":9876543}]})";
    auto hitsRes = mc264::modrinth::parseSearch(searchJson);
    check(hitsRes && hitsRes->size() == 2 && (*hitsRes)[0].id == "AABBCC" &&
              (*hitsRes)[0].title == "Sodium" && (*hitsRes)[0].downloads == 12345678,
          "Modrinth 搜索响应解析");

    const std::string verJson = R"([{"id":"ver1","name":"Sodium 0.6","version_number":"0.6.0",
        "version_type":"release","game_versions":["26.3"],"loaders":["fabric"],
        "files":[{"url":"https://cdn/x.jar","filename":"sodium-0.6.jar","size":2048,
                  "primary":true,"hashes":{"sha1":"abc123"}}]}])";
    auto mversRes = mc264::modrinth::parseVersions(verJson);
    check(mversRes && mversRes->size() == 1 && (*mversRes)[0].gameVersions.size() == 1 &&
              (*mversRes)[0].loaders[0] == "fabric" &&
              (*mversRes)[0].versionType == "release" &&
              mc264::modrinth::primaryFile((*mversRes)[0]) != nullptr &&
              mc264::modrinth::primaryFile((*mversRes)[0])->sha1 == "abc123",
          "Modrinth 版本响应解析");
    check(mc264::modrinth::urlEncode("a b/c") == "a%20b%2Fc", "Modrinth 查询参数转义");

    // 6.2) JSON 大对象：解析不应退化成 O(n²)，重复 key 仍后值覆盖
    {
        std::string big = R"({"objects":{)";
        big.reserve(20000 * 32);
        for (int i = 0; i < 20000; ++i) {
            if (i) big += ',';
            big += "\"k" + std::to_string(i) + "\":{\"hash\":\"h" + std::to_string(i) + "\"}";
        }
        big += "}}";

        const auto t0 = std::chrono::steady_clock::now();
        auto jr = mc264::parseJson(big);
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - t0).count();
        const JValue* objs = jr ? jr->find("objects") : nullptr;
        check(jr && objs && objs->object().size() == 20000, "JSON：2 万 key 对象解析完整");
        check(ms < 5000, "JSON：2 万 key 解析没有退化成 O(n²)（" +
                             std::to_string(ms) + " ms）");

        auto dup = mc264::parseJson(R"({"a":1,"a":2,"b":3})");
        const JValue* a = dup ? dup->find("a") : nullptr;
        check(dup && a && a->number() == 2 && dup->object().size() == 2,
              "JSON：重复 key 仍然后值覆盖");
    }

    // 6.3) 元数据临时路径：同 URL 连续生成也必须唯一
    {
        std::set<fs::path> paths;
        for (int i = 0; i < 1000; ++i)
            paths.insert(mc264::dl::metaTempPath(tmp / "mc264-cache", "https://example.invalid/x"));
        check(paths.size() == 1000, "下载：临时文件名并发唯一");
    }

    {
        fs::create_directories(l.versionDir("26.3+fabric"), ec);
        std::ofstream o(l.versionJson("26.3+fabric"));
        o << R"({"libraries":[{"name":"net.fabricmc:fabric-loader:0.16.9"}]})";
        o.close();
        check(installedLoaderVersion(l, "26.3", "fabric") == "0.16.9",
              "已装加载器版本可从版本 json 读取");
    }
    // 装到 /usr/bin 时改用 XDG 数据目录：at() 必须把 root 当作应用目录
    Layout installed = Layout::at(tmp / "xdg-mc264-test");
    check(installed.appDir == tmp / "xdg-mc264-test" &&
              installed.configFile == tmp / "xdg-mc264-test/.mc264/config.json" &&
              installed.gameDir == tmp / "xdg-mc264-test/minecraft",
          "Layout::at 支持自定义应用目录（安装到只读路径时回落）");

    // 7) 显示后端选择（Wayland 优先，缺插件回退 XWayland，全缺则报错）
    check(choosePlatform("offscreen", true, true, true).plugin == "offscreen",
          "显式 QT_QPA_PLATFORM 一律尊重");
    check(choosePlatform("", true, true, true).plugin == "wayland",
          "Wayland 会话 + wayland 插件 → 原生 wayland");
    auto fallback = choosePlatform("", true, false, true);
    check(fallback.plugin == "xcb" && !fallback.fatal,
          "Wayland 会话缺 wayland 插件 → 回退 xcb（XWayland）");
    check(choosePlatform("", true, false, false).fatal,
          "Wayland 会话两个插件都没有 → 明确报错而不是让 Qt qFatal");
    check(choosePlatform("", false, true, true).plugin == "xcb",
          "X11 会话优先 xcb");
    check(choosePlatform("", false, true, false).plugin == "wayland",
          "未识别为 Wayland 会话且只有 wayland 插件 → 仍可启动");

    // 8) /proc/meminfo 口径：程序占用 / 缓存 / 仅可用
    const char* kMem = R"(MemTotal:       32732120 kB
MemFree:         1048576 kB
MemAvailable:   16777216 kB
Buffers:          262144 kB
Cached:         11534336 kB
SReclaimable:     524288 kB
Shmem:            262144 kB
HugePages_Total:       0
)";
    MemInfo mem = parseMemInfo(kMem);
    check(mem.totalMb == 31964, "内存：总量 31964 MB（32732120 kB）");
    check(mem.availableMb == 16384, "内存：仅可用 16384 MB（MemAvailable）");
    check(mem.usedMb == 15580, "内存：程序占用 = total - available");
    check(mem.cachedMb == 11520, "内存：缓存 = Cached + SReclaimable - Shmem");
    const char* kOld = R"(MemTotal:       8192000 kB
MemFree:         524288 kB
Cached:          2097152 kB
)";
    MemInfo old = parseMemInfo(kOld);
    check(old.availableMb == old.freeMb + old.cachedMb,
          "内存：无 MemAvailable 的老内核用 free + cache 估算");
    MemInfo live = readMemInfo();
#if defined(__APPLE__) || defined(_WIN32)
    check(live.totalMb > 0 && live.availableMb > 0 && live.availableMb <= live.totalMb &&
              live.usedMb + live.availableMb == live.totalMb,
          "内存：本机内存实况可读且口径自洽");
#else
    check(live.totalMb > 0 && live.availableMb > 0 && live.availableMb <= live.totalMb,
          "内存：本机 /proc/meminfo 可读且口径自洽");
#endif

    // 9) 各版本要求的 Java 主版本（26.x=25，1.20+=21，1.17~1.19=17，更早=8）
    check(javaMajorForVersionName("26.3") == 25, "Java 要求：26.3 → 25");
    check(javaMajorForVersionName("1.21.4") == 21, "Java 要求：1.21.4 → 21");
    check(javaMajorForVersionName("1.20.1") == 21, "Java 要求：1.20.1 → 21");
    check(javaMajorForVersionName("1.17.1") == 17, "Java 要求：1.17.1 → 17");
    check(javaMajorForVersionName("1.12.2") == 8, "Java 要求：1.12.2 → 8");
    check(requiredJavaMajor(l, "26.3") == 25, "Java 要求：有 version json 时读 javaVersion.majorVersion");
    check(requiredJavaMajor(l, "1.20.1") == 21, "Java 要求：没有 json 时按版本号推断");

    // 9.5) Modrinth 版本里的前置（dependencies）解析
    {
        const std::string kVer = R"([{
            "id": "ver-1", "version_number": "1.2.3", "name": "demo",
            "game_versions": ["1.21.1"], "loaders": ["fabric"],
            "files": [{"url": "https://example.invalid/a.jar", "filename": "a.jar",
                       "hashes": {"sha1": "abc"}, "primary": true}],
            "dependencies": [
                {"version_id": "depv", "project_id": "P1", "dependency_type": "required"},
                {"project_id": "P2", "dependency_type": "optional"},
                {"file_name": "some-non-modrinth-mod.jar", "dependency_type": "required"}
            ]
        }])";
        auto vsRes = mc264::modrinth::parseVersions(kVer);
        check(vsRes && vsRes->size() == 1, "Modrinth：版本数组解析");
        const auto& vs = *vsRes;
        check(vs[0].dependencies.size() == 3, "Modrinth：dependencies 全部保留");
        check(vs[0].dependencies[0].projectId == "P1" && vs[0].dependencies[0].versionId == "depv" &&
                  vs[0].dependencies[0].type == "required",
              "Modrinth：required 前置带 project/version id");
        check(vs[0].dependencies[2].projectId.empty() &&
                  vs[0].dependencies[2].fileName == "some-non-modrinth-mod.jar",
              "Modrinth：只有 file_name 的前置（非 Modrinth 项目）能识别");
        check(mc264::modrinth::primaryFile(vs[0]) != nullptr &&
                  mc264::modrinth::primaryFile(vs[0])->filename == "a.jar",
              "Modrinth：主文件选择");
    }

    // 10) Noctalia 色板解析 / 路径搜索 / niri 会话识别
    {
        const std::string kPal = R"(
# comment line
primary = "#004890"
on_primary = "#ffffff"
background = "#f9f9ff"
on_surface = "#191c21"
surface_container_low = "#f2f3fb"
broken = "not-a-color"
)";
        M3Palette pal = parseM3Palette(kPal, (tmp / "palette.toml").string());
        check(pal.valid(), "色板：background / on_surface / primary 齐了才算有效");
        check(pal.get("primary") == "#004890", "色板：键值解析");
        check(pal.get("outline", "#000000") == "#000000", "色板：缺字段走回退值");
        check(pal.colors.find("broken") == pal.colors.end(), "色板：非法颜色被丢弃");
        check(!pal.dark(), "色板：浅色背景判为亮色");

        M3Palette darkPal = parseM3Palette(
            "background = \"#101318\"\non_surface = \"#e4e6eb\"\nprimary = \"#a8c7fa\"\n");
        check(darkPal.dark(), "色板：深色背景判为暗色");
        check(!parseM3Palette("primary = \"#004890\"\n").valid(), "色板：缺背景/正文时不算有效");

        const std::string palettePath = (tmp / "mc264-palette-test.toml").string();
        setenv("MC264_PALETTE", palettePath.c_str(), 1);
        const auto cands = paletteCandidates();
        check(!cands.empty() && cands.front() == fs::path(palettePath),
              "色板：MC264_PALETTE 覆盖默认搜索路径");
        unsetenv("MC264_PALETTE");

        setenv("NIRI_SOCKET", "/run/user/1000/niri.test.sock", 1);
        check(isNiriSession(), "会话：NIRI_SOCKET 存在 → niri");
        unsetenv("NIRI_SOCKET");
        setenv("XDG_CURRENT_DESKTOP", "sway", 1);
        setenv("XDG_SESSION_DESKTOP", "sway", 1);
        check(!isNiriSession(), "会话：非 niri 桌面名 → 不是 niri");
        setenv("XDG_CURRENT_DESKTOP", "niri", 1);
        check(isNiriSession(), "会话：XDG_CURRENT_DESKTOP=niri → niri");
    }

    // 11) 只读安装与显式目录：数据根可信，系统目录仍硬拒绝
    {
        const fs::path dataRoot = tmp / "mc264-layout-test";
        Layout data = Layout::at(dataRoot);
        check(data.writable().has_value(), "布局：数据根自身可写");
        Layout same = Layout::at(dataRoot, (dataRoot / "minecraft").string());
        check(same.writable().has_value(), "布局：游戏目录在数据根之下时可写");
        Layout bad = Layout::detect(systemCritical / "bin/mc264-core", (dataRoot / "minecraft").string());
        check(!bad.writable().has_value(), "布局：系统程序目录不能作为沙箱根");
        const fs::path homePickPath =
#ifdef _WIN32
            root / "home-pick/Games/mc264";
#else
            "/home/bus/Games/mc264";
#endif
        Layout homePick = Layout::at(dataRoot, homePickPath.string());
        check(homePick.writable().has_value(), "布局：用户显式选择的游戏目录允许写入");
        Layout danger = Layout::at(dataRoot, (systemCritical / "mc264").string());
        check(!danger.writable().has_value(), "布局：显式选系统目录仍然拒绝");
    }

    // 12) 加载器版本（26.3+fabric）要用父版本的 client jar
    {
        std::string e;
        fs::create_directories(l.versionDir("26.3+fabric"), ec);
        { std::ofstream o(l.versionJson("26.3+fabric")); o << kFakeVersion; }
        { std::ofstream o(l.versionJar("26.3")); o << "fake-jar"; }   // 父版本 jar

        Config lc;
        lc.version = "26.3";
        lc.profile = "fabric";
        lc.arch = "x86_64";
        VersionMeta lvm = loadVersion(l, lc);
        check(lvm.ok(), "加载器版本：json 能解析 " + lvm.error);
        bool hasParentJar = false, hasOwnJar = false;
        for (const auto& p : lvm.classpath) {
            const auto generic = fs::path(p).generic_string();
            if (generic.find("26.3/26.3.jar") != std::string::npos) hasParentJar = true;
            if (generic.find("26.3+fabric/26.3+fabric.jar") != std::string::npos) hasOwnJar = true;
        }
        check(hasParentJar && !hasOwnJar, "加载器版本：classpath 用父版本 jar，不塞不存在的自身 jar");

        Config noParent;
        noParent.version = "1.21.9";   // 没有这个版本
        noParent.profile = "fabric";
        noParent.arch = "x86_64";
        VersionMeta miss = loadVersion(l, noParent);
        check(!miss.ok() && miss.error.find("缺少版本 json") != std::string::npos,
              "加载器版本：父版本缺失时报缺 json");
    }

    // 13) 本地文件管理：mods 启用/禁用、启动日志保留
    {
        std::string e;
        fs::path d = root / "ent";
        fs::create_directories(d / "world", ec);
        { std::ofstream o(d / "a.jar"); o << "jar"; }
        { std::ofstream o(d / "b.jar.disabled"); o << "jar"; }

        auto list = listEntries(d);
        check(list.size() == 3, "文件管理：列出 3 项（含子目录）");
        std::string bName;
        bool bDisabled = false;
        for (const auto& x : list)
            if (x.name == "b.jar") { bName = x.name; bDisabled = !x.enabled; }
        check(bName == "b.jar" && bDisabled, "文件管理：.disabled 显示为禁用且名称去掉后缀");

        fs::path bPath = d / "b.jar.disabled";
        check(setEntryEnabled(bPath, true).has_value(), "文件管理：启用（去 .disabled）");
        check(fs::exists(d / "b.jar") && !fs::exists(bPath), "文件管理：启用后文件已改名");
        check(setEntryEnabled(d / "b.jar", false).has_value(), "文件管理：禁用（加 .disabled）");
        check(fs::exists(bPath), "文件管理：禁用后文件带 .disabled");

        fs::path note = root / "note";
        auto logRes = newLogPath(note, "26.3+fabric");
        const fs::path logPath = logRes ? *logRes : fs::path{};
        check(!logPath.empty() && fs::is_directory(note), "日志：note 目录会创建");
        check(logPath.filename().string().rfind("launch-26.3-fabric-", 0) == 0,
              "日志：文件名含版本标签与时间");
        for (int i = 0; i < 12; ++i) { std::ofstream o(note / ("x" + std::to_string(i) + ".log")); o << i; }
        int removed = pruneLogs(note, 10);
        int left = 0;
        for (const auto& f : fs::directory_iterator(note))
            if (f.path().extension() == ".log") ++left;
        check(removed == 2 && left == 10, "日志：只保留最近 10 个");
    }

    // 14) 回收站：移入 → 列出 → 恢复 → 清空
    {
        std::string e;
        const fs::path trash = root / "trash";
        const fs::path saves = root / "saves";
        fs::create_directories(saves / "My World" / "region", ec);
        { std::ofstream o(saves / "My World" / "level.dat"); o << "level-data"; }

        auto movedRes = moveToTrash(saves / "My World", trash);
        check(movedRes.has_value(), "回收站：世界移入成功 " + movedRes.error_or(""));
        check(!fs::exists(saves / "My World"), "回收站：原位置已清空");
        auto trashItems = listTrash(trash);
        check(trashItems.size() == 1 && trashItems[0].isDir && trashItems[0].name == "My World",
              "回收站：能列出目录条目");
        check(trashItems[0].original == saves / "My World", "回收站：记录了原始路径");
        check(trashItems[0].size >= 10, "回收站：统计出条目大小");

        const auto restored = restoreTrash(trashItems[0]);
        check(restored.has_value(), "回收站：恢复成功 " + restored.error_or(""));
        check(fs::exists(saves / "My World" / "level.dat"), "回收站：文件回到原处");
        check(listTrash(trash).empty(), "回收站：恢复后条目消失");

        // 原位置被占用时恢复，不能覆盖
        check(moveToTrash(saves / "My World", trash).has_value(), "回收站：再次移入");
        fs::create_directories(saves / "My World", ec);
        { std::ofstream o(saves / "My World" / "level.dat"); o << "new-level"; }
        auto again = listTrash(trash);
        check(again.size() == 1 && restoreTrash(again[0]).has_value(),
              "回收站：同名时恢复不覆盖");
        check(fs::exists(saves / "My World" / "level.dat") &&
                  fs::exists(saves / "My World (2)" / "level.dat"),
              "回收站：重名自动加序号，两份都在");

        // 已经在回收站里的东西不能再套一层
        check(moveToTrash(saves / "My World (2)", trash).has_value(), "回收站：第三次移入");
        auto third = listTrash(trash);
        check(third.size() == 1 && !moveToTrash(third[0].payload, trash).has_value(),
              "回收站：拒绝把回收站里的东西再移进去");

        uint64_t freed = 0;
        const int n = emptyTrash(trash, freed);
        check(n > 0 && listTrash(trash).empty(), "回收站：清空后没有条目");
        check(freed >= 10, "回收站：清空后报告释放字节");
    }

    // 15) 崩溃摘要：拼接本次日志 / latest.log / hs_err / crash-report
    {
        std::string e;
        Layout cl = Layout::at(root / "crash", "");
        (void)cl.ensure();
        const auto crashVdir = cl.versionDir("26.3");
        fs::create_directories(crashVdir / "logs", ec);
        fs::create_directories(crashVdir / "crash-reports", ec);
        { std::ofstream o(crashVdir / "logs" / "latest.log"); o << "line-a\nline-b\n"; }
        { std::ofstream o(crashVdir / "hs_err_pid123.log"); o << "SIGSEGV at foo\n"; }
        { std::ofstream o(crashVdir / "crash-reports" / "crash-2026-11-16.txt"); o << "Description: crash\n"; }
        const fs::path launchLog = cl.gameDir / "note" / "launch-x.log";
        fs::create_directories(cl.gameDir / "note", ec);
        { std::ofstream o(launchLog); o << "launcher line\n"; }

        auto repRes = collectCrashReport(cl, "26.3", launchLog, 1);
        check(repRes && fs::is_regular_file(*repRes),
              "崩溃摘要：文件已生成 " + repRes.error_or(""));
        const fs::path rep = repRes ? *repRes : fs::path{};
        auto textRes = fsx::readText(rep);
        check(textRes.has_value(), "崩溃摘要：能读回 " + textRes.error_or(""));
        const std::string& text = *textRes;
        check(text.find("退出码 : 1") != std::string::npos, "崩溃摘要：包含退出码");
        check(text.find("launcher line") != std::string::npos, "崩溃摘要：包含本次启动日志");
        check(text.find("line-b") != std::string::npos, "崩溃摘要：包含 latest.log");
        check(text.find("SIGSEGV at foo") != std::string::npos, "崩溃摘要：包含 hs_err");
        check(text.find("Description: crash") != std::string::npos, "崩溃摘要：包含 crash-report");

        std::string many;
        for (int i = 0; i < 300; ++i) many += "l" + std::to_string(i) + "\n";
        const std::string tail = tailLines(many, 10);
        check(tail.find("l299\n") != std::string::npos && tail.find("l288\n") == std::string::npos,
              "崩溃摘要：只留最后 N 行");
    }

    // 游戏显示后端配置往返
    {
        Config dc;
        dc.gameDisplay = "wayland";
        Config back = Config::fromJson(dc.toJson());
        check(back.gameDisplay == "wayland", "配置：gameDisplay 可往返");
        check(Config{}.gameDisplay == "auto", "配置：gameDisplay 默认 auto");
    }

    // 按版本隔离的 JVM / 显示设置
    {
        Config versionCfg;
        VersionOptions opt;
        opt.extraJvmArgs = {"-Dfoo=1", "-XX:+UseG1GC"};
        opt.language = "zh_cn";
        opt.gameDisplay = "wayland";
        opt.appliedLanguage = "zh_cn";
        versionCfg.versionOptions["26.3+fabric"] = opt;
        Config back = Config::fromJson(versionCfg.toJson());
        const auto it = back.versionOptions.find("26.3+fabric");
        check(it != back.versionOptions.end() && it->second.extraJvmArgs.size() == 2 &&
                  it->second.language == "zh_cn" && it->second.gameDisplay == "wayland" &&
                  it->second.appliedLanguage == "zh_cn",
              "配置：按版本的 JVM/显示设置可往返");
    }

    // 加载器目录被删/未装时退回原版
    {
        Layout ll = Layout::at(root / "launcher");
        std::string e;
        (void)ll.ensure();
        fs::create_directories(ll.versionDir("26.3"), ec);
        { std::ofstream o(ll.versionJson("26.3")); o << kFakeVersion; }
        Config cc;
        cc.version = "26.3";
        cc.profile = "quilt";
        cc.arch = "x86_64";
        check(effectiveVersionId(ll, cc) == "26.3", "版本目录：没有 +quilt 时退回原版");
        check(isolatedGameDir(ll, cc).filename().string() == "26.3", "版本目录：隔离目录也退回原版");

        fs::create_directories(ll.versionDir("26.3+quilt"), ec);
        { std::ofstream o(ll.versionJson("26.3+quilt")); o << kFakeVersion; }
        check(effectiveVersionId(ll, cc) == "26.3+quilt", "版本目录：有 +quilt 时用加载器版本");

        Config missing;
        missing.version = "26.4-snapshot-8";
        missing.profile = "quilt";
        missing.arch = "x86_64";
        check(effectiveVersionId(ll, missing) == "26.4-snapshot-8+quilt",
              "版本目录：两个都没有时返回原名（报错能指到具体文件）");
    }

    // 游戏语言写进 options.txt
    {
        std::string e;
        fs::path gd = root / "langtest";
        fs::create_directories(gd, ec);
        { std::ofstream o(gd / "options.txt"); o << "fov:70\nlang:en_us\nfoo:1\n"; }
        const auto langWrote = applyGameLanguage(gd, "zh_cn");
        check(langWrote.has_value(), "语言：写入 options.txt 成功 " + langWrote.error_or(""));
        auto textRes = fsx::readText(gd / "options.txt");
        check(textRes.has_value(), "语言：options.txt 能读回");
        const std::string& text = *textRes;
        check(text.find("lang:zh_cn") != std::string::npos, "语言：lang 行被改成 zh_cn");
        check(text.find("fov:70") != std::string::npos && text.find("foo:1") != std::string::npos,
              "语言：其他设置行原样保留");
        check(text.find("lang:en_us") == std::string::npos, "语言：不再有 en_us");

        fs::path fresh = root / "langfresh";
        check(applyGameLanguage(fresh, "ja_jp").has_value(), "语言：没有 options.txt 时直接创建");
        auto freshText = fsx::readText(fresh / "options.txt");
        check(freshText && freshText->find("lang:ja_jp") != std::string::npos,
              "语言：新文件里是 ja_jp");

        Config lc;
        lc.language = "en_us";
        check(effectiveGameLanguage(lc) == "en_us", "语言：显式设置优先");
        lc.language.clear();
        check(effectiveGameLanguage(lc) == detectSystemLanguage(), "语言：空则跟随系统");
    }

    // 16) 沙箱根探测锚点（旧 bug：探测 src/build_263.cpp，永远失败）+ expected 错误路径
    {
        const fs::path repo = fs::current_path();
        check(mc264::safe::defaultSandboxRoot() == mc264::safe::normalize(repo),
              "沙箱：仓库根下探测到仓库根（旧锚点 src/build_263.cpp 不存在，永远退化成 cwd）");

        const std::string sandboxEnv = (tmp / "mc264-sandbox-env").string();
        setenv("MC264_SANDBOX_ROOT", sandboxEnv.c_str(), 1);
        check(mc264::safe::defaultSandboxRoot() == mc264::safe::normalize(fs::path(sandboxEnv)),
              "沙箱：MC264_SANDBOX_ROOT 优先");
        unsetenv("MC264_SANDBOX_ROOT");

        mc264::safe::Policy pol;
        pol.sandboxRoot = repo;
        auto denied = mc264::safe::checkWrite(systemCritical / "mc264-test.conf", pol);
        check(!denied && denied.error().find("拒绝写入受保护目录") != std::string::npos,
              "沙箱：系统目录被拒且消息不变");
        auto inside = mc264::safe::checkWrite(repo / "minecraft" / "x.txt", pol);
        check(inside && *inside == mc264::safe::normalize(repo / "minecraft" / "x.txt"),
              "沙箱：沙箱内的写入目标放行并规范化");

        // fs_util：错误路径 + humanSize 必须与旧输出逐字一致
        auto missing = mc264::fsx::readText(repo / "build" / "no-such-file-263.json");
        check(!missing && missing.error().find("无法读取") != std::string::npos,
              "fs_util：缺文件返回错误且含路径");
        check(mc264::fsx::humanSize(512) == "512 B", "fs_util：humanSize 512 B");
        check(mc264::fsx::humanSize(1024) == "1.0 KB", "fs_util：humanSize 1024 → 1.0 KB");
        check(mc264::fsx::humanSize(1536) == "1.5 KB", "fs_util：humanSize 1536 → 1.5 KB");
        check(mc264::fsx::humanSize(1048576) == "1.0 MB", "fs_util：humanSize 1 MiB → 1.0 MB");
        check(mc264::fsx::humanSize(1073741824) == "1.0 GB", "fs_util：humanSize 1 GiB → 1.0 GB");

        // 路径上已有同名普通文件时，makeDirs 必须失败而不是静默成功
        const fs::path clash = root / "dirtest" / "as-file";
        fs::create_directories(clash.parent_path(), ec);
        { std::ofstream o(clash); o << "x"; }
        auto bad = mc264::fsx::makeDirs(clash);
        check(!bad && bad.error().find("创建目录失败") != std::string::npos,
              "fs_util：文件当目录用时报错");

        // Config::load 的 expected 错误路径：不存在 / 非法 JSON 都返回错误而非崩溃
        Config nc;
        check(!nc.load(root / "no-such-config.json").has_value(), "Config::load：缺文件返回错误");
        { std::ofstream o(root / "bad-config.json"); o << "{ bad json"; }
        check(!nc.load(root / "bad-config.json").has_value(), "Config::load：非法 JSON 返回错误");
    }

    // 17) P3：JSON 现代化（string_view 零拷贝 / 严格文法 / to_chars 往返）
    {
        const std::string_view sv = R"({"a": 1})";
        auto j = mc264::parseJson(sv);
        check(j && mc264::jnum(*j, "a") == 1, "JSON：string_view 输入直接解析");

        for (const char* bad : {"01", "1.", ".5", "+1", "1e", "tru", "{\"a\": 01}"}) {
            check(!mc264::parseJson(bad), std::string("JSON：严格文法拒绝 ") + bad);
        }
        auto off = mc264::parseJson("{\"a\": 01}");
        check(!off && off.error().find("(offset ") != std::string::npos,
              "JSON：严格文法错误的 offset 定位");

        auto intj = mc264::parseJson("2048");
        const std::string dumpedInt = intj ? mc264::jsonDump(*intj, 0) : "";
        check(intj && dumpedInt.find("2048") != std::string::npos &&
                  dumpedInt.find("2048.") == std::string::npos,
              "JSON：整数 2048 输出不带小数点");
        for (const char* lit : {"0.1", "1e308", "-0"}) {
            auto a = mc264::parseJson(lit);
            check(a.has_value(), std::string("JSON：数字解析 ") + lit);
            auto b = a ? mc264::parseJson(mc264::jsonDump(*a, 0)) : mc264::Result<JValue>(mc264::fail("x"));
            check(b && b->number() == a->number(), std::string("JSON：数字往返 ") + lit);
        }

        mc264::JValue esc = mc264::JValue::stringV(std::string(1, '\x01'));
        check(mc264::jsonDump(esc, 0).find("\\u0001") != std::string::npos,
              "JSON：控制字符转义为小写 \\u");

        check(mc264::jstr(*j, "missing", "dflt") == "dflt" && mc264::jbool(*j, "missing", true) &&
                  mc264::jnum(*j, "missing", 7) == 7 && mc264::jstrings(*j, "missing").empty(),
              "JSON：便捷取值缺字段走默认值");
    }

    // 18) P4：ZIP（crc 编译期表 / Archive 禁拷贝 / Writer→Archive 往返与权限位）
    {
        static_assert(!std::is_copy_constructible_v<mc264::zip::Archive>,
                      "Archive 持有 FILE*，必须禁止拷贝");
        check(mc264::zip::crc32(reinterpret_cast<const uint8_t*>("123456789"), 9) == 0xCBF43926u,
              "ZIP：CRC32 已知向量 0xCBF43926");

        const fs::path zpath = root / "zip" / "roundtrip.zip";
        const std::string payload = "native-bytes-0123456789";
        {
            mc264::zip::Writer w;
            check(w.open(zpath).has_value(), "ZIP：Writer 打开");
            check(w.addBytes("META-INF/config.json", "{\"a\":1}\n", 0644).has_value(),
                  "ZIP：写文本条目");
            check(w.addEntry("natives/libtest.so",
                             std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(payload.data()),
                                                      payload.size()),
                             0755, 0,
                             std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(payload.data()),
                                                      payload.size()))
                      .has_value(),
                  "ZIP：写 STORED 二进制条目");
            check(w.finish().has_value(), "ZIP：Writer 收尾");
            check(w.entries().size() == 2 && w.bytesWritten() > 0, "ZIP：条目计数与字节数");
        }
        {
            mc264::zip::Archive ar;
            check(ar.openFile(zpath).has_value(), "ZIP：Archive 打开刚写的包");
            check(ar.entries().size() == 2, "ZIP：读回两个条目");
            const mc264::zip::Entry* so = nullptr;
            for (const auto& e : ar.entries())
                if (e.name == "natives/libtest.so") so = &e;
            check(so != nullptr, "ZIP：能找到 .so 条目");
            if (so) {
                auto data = ar.read(*so);
                check(data && std::string(data->begin(), data->end()) == payload,
                      "ZIP：内容与 CRC 往返一致");
                check((so->unixMode & 0777) == 0755, "ZIP：权限位往返一致");
            }
            const fs::path ex = root / "zip" / "extract";
            check(ar.extractAll(ex).has_value(), "ZIP：extractAll 成功");
            const fs::path soFile = ex / "natives" / "libtest.so";
#ifdef _WIN32
            struct _stat64 st{};
            check(fs::is_regular_file(soFile) && ::_wstat64(soFile.c_str(), &st) == 0 &&
                      (st.st_mode & _S_IWRITE) != 0,
                  "ZIP：Windows 解包后文件存在且可写");
#else
            struct stat st{};
            check(fs::is_regular_file(soFile) && ::stat(soFile.c_str(), &st) == 0 &&
                      (st.st_mode & 0777) == 0755,
                  "ZIP：解包后权限位为 0755");
#endif
        }

#if defined(MC264_WITH_ZLIB) || defined(MC264_WITH_MINIZ)
        // RFC 1951 raw DEFLATE("abc")，覆盖 Windows 内置 miniz 后端。
        {
            const std::string abc = "abc";
            const std::uint8_t compressed[] = {0x4b, 0x4c, 0x4a, 0x06, 0x00};
            const auto plain = std::span<const std::uint8_t>(
                reinterpret_cast<const std::uint8_t*>(abc.data()), abc.size());
            const fs::path deflatedPath = root / "zip" / "deflated.zip";
            mc264::zip::Writer w;
            check(w.open(deflatedPath).has_value(), "ZIP：DEFLATE 测试包打开");
            check(w.addEntry("abc.txt", plain, 0644, 8,
                             std::span<const std::uint8_t>(compressed, sizeof(compressed))).has_value(),
                  "ZIP：写入 raw DEFLATE 条目");
            check(w.finish().has_value(), "ZIP：DEFLATE 测试包收尾");
            mc264::zip::Archive ar;
            check(ar.openFile(deflatedPath).has_value(), "ZIP：DEFLATE 测试包读取");
            auto data = ar.entries().empty() ? mc264::Result<std::vector<std::uint8_t>>(mc264::fail("空包"))
                                              : ar.read(ar.entries().front());
            check(data && std::string(data->begin(), data->end()) == abc,
                  "ZIP：miniz/zlib 能还原 raw DEFLATE 内容");
        }
#endif

        // 损坏的包必须报错而不是崩溃
        { std::ofstream o(root / "zip" / "broken.zip"); o << "not a zip at all"; }
        mc264::zip::Archive bad;
        check(!bad.openFile(root / "zip" / "broken.zip").has_value(), "ZIP：坏包返回错误");
    }

    // 19) P5：SHA1（已知向量 / hex 幂等 / 分块等价 / sha1Matches 语义）
    {
        static_assert(!std::is_copy_constructible_v<mc264::dl::Sha1>,
                      "Sha1 是流式状态，必须禁止拷贝");
        const std::string abc = "abc";
        const auto* abcp = reinterpret_cast<const std::uint8_t*>(abc.data());
        mc264::dl::Sha1 s;
        s.update(std::span<const std::uint8_t>(abcp, abc.size()));
        const std::string h1 = s.hex();
        check(h1 == "a9993e364706816aba3e25717850c26c9cd0d89d", "SHA1：\"abc\" 已知向量");
        check(s.hex() == h1, "SHA1：hex() 连调两次结果相同（旧版破坏状态）");

        mc264::dl::Sha1 s2;
        for (std::size_t i = 0; i < abc.size(); ++i)
            s2.update(std::span<const std::uint8_t>(abcp + i, 1));
        check(s2.hex() == h1, "SHA1：逐字节 update 与一次性等价");

        const fs::path shaFile = root / "sha" / "abc.bin";
        fs::create_directories(shaFile.parent_path(), ec);
        { std::ofstream o(shaFile, std::ios::binary); o << abc; }
        auto ofRes = mc264::dl::Sha1::ofFile(shaFile);
        check(ofRes && *ofRes == h1, "SHA1：ofFile 与内存摘要一致");

        auto okMatch = mc264::dl::sha1Matches(shaFile, h1);
        check(okMatch && *okMatch, "SHA1：sha1Matches 命中");
        auto upper = mc264::dl::sha1Matches(shaFile, "A9993E364706816ABA3E25717850C26C9CD0D89D");
        check(upper && *upper, "SHA1：sha1Matches 大小写不敏感");
        auto missMatch = mc264::dl::sha1Matches(shaFile, std::string(40, '0'));
        check(missMatch && !*missMatch, "SHA1：sha1Matches 不匹配返回 false");
        auto emptyExp = mc264::dl::sha1Matches(shaFile, "");
        check(emptyExp && *emptyExp, "SHA1：空期望值退化为存在性检查");
        auto noFile = mc264::dl::sha1Matches(root / "sha" / "nope.bin", "");
        check(noFile && !*noFile, "SHA1：文件不存在时存在性检查为 false");
    }

    // 20) P6：Config 字段表（往返 / 键顺序 / 非法值回退 / 缺字段默认）
    {
        Config allFields;
        allFields.version = "26.3"; allFields.username = "Alex"; allFields.javaPath = "/usr/bin/java";
        allFields.mirror = "bmclapi"; allFields.arch = "aarch64"; allFields.gameDir = "/tmp/gd";
        allFields.autoMemory = false; allFields.memoryMb = 8192; allFields.minMemoryMb = 512; allFields.jobs = 6;
        allFields.fabric = true; allFields.profile = "quilt"; allFields.language = "zh_cn";
        allFields.appliedLanguage = "zh_cn";
        allFields.gameDisplay = "wayland"; allFields.themeSource = "noctalia";
        allFields.extraJvmArgs = {"-Dfoo=1", "-Db=2"};
        allFields.components = {"jar", "assets"};
        VersionOptions vo;
        vo.extraJvmArgs = {"-Xmx1G"};
        vo.language = "ja_jp";
        vo.gameDisplay = "x11";
        vo.appliedLanguage = "ja_jp";
        allFields.versionOptions["26.3+fabric"] = vo;

        const JValue j = allFields.toJson();
        const Config back = Config::fromJson(j);
        check(back.username == "Alex" && back.javaPath == "/usr/bin/java" &&
                  back.mirror == "bmclapi" && back.arch == "aarch64" &&
                  back.gameDir == "/tmp/gd" && !back.autoMemory && back.memoryMb == 8192 &&
                  back.minMemoryMb == 512 && back.jobs == 6 && back.fabric &&
                  back.profile == "quilt" && back.language == "zh_cn" &&
                  back.appliedLanguage == "zh_cn" && back.gameDisplay == "wayland" &&
                  back.themeSource == "noctalia" && back.extraJvmArgs.size() == 2 &&
                  back.components.size() == 2,
              "Config：字段表全字段往返一致");
        const auto itv = back.versionOptions.find("26.3+fabric");
        check(itv != back.versionOptions.end() && itv->second.language == "ja_jp" &&
                  itv->second.gameDisplay == "x11" && itv->second.extraJvmArgs.size() == 1,
              "Config：versionOptions 往返一致");

        // 键顺序必须是旧顺序（写回后 diff 稳定、旧版本也能读）
        const std::string dumped = mc264::jsonDump(j, 0);
        const char* keys[] = {"version", "username", "javaPath", "mirror", "arch", "gameDir",
                              "autoMemory", "memoryMb", "minMemoryMb", "jobs", "fabric", "profile",
                              "language", "appliedLanguage", "gameDisplay", "themeSource",
                              "extraJvmArgs", "components", "versionOptions"};
        std::size_t pos = 0;
        bool ordered = true;
        for (const char* k : keys) {
            const std::size_t at = dumped.find(std::string("\"") + k + "\"");
            if (at == std::string::npos || at < pos) { ordered = false; break; }
            pos = at;
        }
        check(ordered, "Config：JSON 键顺序与旧版一致");

        auto bad = mc264::parseJson(
            R"({"themeSource":"neon","gameDisplay":"drm","memoryMb":64,"jobs":3})");
        const Config fixed = Config::fromJson(*bad);
        check(fixed.themeSource == "auto" && fixed.gameDisplay == "auto" && fixed.memoryMb == 256,
              "Config：非法枚举回退 auto、内存钳到 256");
        check(fixed.version == "26.3" && fixed.mirror == "official" && fixed.jobs == 3,
              "Config：缺字段走默认值");

        auto extra = mc264::parseJson(R"({"username":"S","unknownKey":{"a":1},"memoryMb":"oops"})");
        const Config keep = Config::fromJson(*extra);
        check(keep.username == "S" && keep.memoryMb == 4096,
              "Config：未知键忽略、类型不符不覆盖");
    }

    std::cout << "core: " << passed << " 项通过\n";
    return 0;
}