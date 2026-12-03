// modrinth.hpp -- Modrinth 公开 API 的最小封装：搜索 / 版本列表 / 下载
// 不需要 API key，走系统 curl（复用 download.hpp 的 fetchText / fetchOne）
#pragma once

#include "download.hpp"
#include "fs_util.hpp"
#include "mini_json.hpp"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <set>
#include <string>
#include <vector>

namespace mc263::modrinth {

namespace fs = std::filesystem;
using mc263::JValue;

struct Hit {
    std::string id;  // project_id（搜索不到时退回 slug）
    std::string title;
    std::string author;
    std::string description;
    uint64_t downloads = 0;
};

struct File {
    std::string url;
    std::string filename;
    std::string sha1;
    uint64_t size = 0;
    bool primary = false;
};

// Modrinth 的 dependencies：type = required / optional / incompatible / embedded。
// project_id 为空时说明它不是 Modrinth 上的项目（只有 file_name 提示），只能手动下载。
struct Dependency {
    std::string projectId;
    std::string versionId;
    std::string fileName;
    std::string type;
};

struct Version {
    std::string id;
    std::string projectId;   // /version_file 查询时会带回来，更新检查要用
    std::string name;
    std::string number;
    std::string versionType;  // release / beta / alpha
    std::vector<std::string> gameVersions;
    std::vector<std::string> loaders;
    std::vector<File> files;
    std::vector<Dependency> dependencies;
};

struct Project {
    std::string id, slug, title, projectType;
};

inline std::string urlEncode(const std::string& s) {
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    out.reserve(s.size() * 3);
    for (unsigned char c : s) {
        const bool safe = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                          (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~';
        if (safe) {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(hex[c >> 4]);
            out.push_back(hex[c & 0x0F]);
        }
    }
    return out;
}

[[nodiscard]] inline Result<std::vector<Hit>> parseSearch(std::string_view text) {
    if (text.empty()) return mc263::fail("响应为空");
    auto jr = mc263::parseJson(text);
    if (!jr) return mc263::fail(jr.error());
    const JValue* hits = jr->find("hits");
    if (!hits || !hits->isArray()) return mc263::fail("响应里没有 hits 数组");
    std::vector<Hit> out;
    for (const JValue& h : hits->array()) {
        Hit x;
        x.id = jstr(h, "project_id");
        if (x.id.empty()) x.id = jstr(h, "slug");
        x.title = jstr(h, "title");
        x.author = jstr(h, "author");
        x.description = jstr(h, "description");
        x.downloads = static_cast<uint64_t>(jnum(h, "downloads", 0));
        if (!x.id.empty()) out.push_back(std::move(x));
    }
    return out;
}

inline Version parseVersionObject(const JValue& v) {
    Version x;
    x.id = jstr(v, "id");
    x.projectId = jstr(v, "project_id");
    x.name = jstr(v, "name");
    x.number = jstr(v, "version_number");
    x.versionType = jstr(v, "version_type");
    x.gameVersions = jstrings(v, "game_versions");
    x.loaders = jstrings(v, "loaders");
    if (const JValue* fl = v.find("files"); fl && fl->isArray()) {
        for (const JValue& f : fl->array()) {
            File file;
            file.url = jstr(f, "url");
            file.filename = jstr(f, "filename");
            file.size = static_cast<uint64_t>(jnum(f, "size", 0));
            file.primary = jbool(f, "primary", false);
            if (const JValue* hs = f.find("hashes")) file.sha1 = jstr(*hs, "sha1");
            if (!file.url.empty()) x.files.push_back(std::move(file));
        }
    }
    if (const JValue* dp = v.find("dependencies"); dp && dp->isArray()) {
        for (const JValue& d : dp->array()) {
            Dependency dep;
            dep.projectId = jstr(d, "project_id");
            dep.versionId = jstr(d, "version_id");
            dep.fileName = jstr(d, "file_name");
            dep.type = jstr(d, "dependency_type");
            if (dep.type.empty()) dep.type = "required";
            if (!dep.projectId.empty() || !dep.fileName.empty()) x.dependencies.push_back(std::move(dep));
        }
    }
    return x;
}

[[nodiscard]] inline Result<std::vector<Version>> parseVersions(std::string_view text) {
    if (text.empty()) return mc263::fail("响应为空");
    auto jr = mc263::parseJson(text);
    if (!jr) return mc263::fail(jr.error());
    if (!jr->isArray()) return mc263::fail("响应不是版本数组");
    std::vector<Version> out;
    out.reserve(jr->array().size());
    for (const JValue& v : jr->array()) out.push_back(parseVersionObject(v));
    return out;
}

// 选主文件；没有 primary 标记就取第一个 .jar
inline const File* primaryFile(const Version& v) {
    for (const File& f : v.files) if (f.primary) return &f;
    for (const File& f : v.files)
        if (f.filename.ends_with(".jar")) return &f;
    return v.files.empty() ? nullptr : &v.files.front();
}

[[nodiscard]] inline Result<std::vector<Hit>> search(std::string_view query, std::string_view loader,
                                                    std::string_view gameVersion, std::string_view sort,
                                                    const fs::path& cacheDir,
                                                    std::string_view projectType = "mod") {
    std::string facets = "[[\"project_type:" + std::string(projectType) + "\"]";
    // 资源包 / 光影没有加载器分类；只有 Mod 才加 categories 过滤
    if (projectType == "mod") {
        // Quilt 强兼容 Fabric：选 Quilt 时把 fabric 类目也带上（内层数组 = OR）
        if (loader == "quilt") facets += ",[\"categories:quilt\",\"categories:fabric\"]";
        else if (!loader.empty()) facets += ",[\"categories:" + std::string(loader) + "\"]";
    }
    if (!gameVersion.empty()) facets += ",[\"versions:" + std::string(gameVersion) + "\"]";
    facets += "]";
    const std::string index = sort.empty() ? "downloads" : std::string(sort);
    const std::string url = "https://api.modrinth.com/v2/search?limit=20&index=" + index +
                            "&query=" + urlEncode(std::string(query)) + "&facets=" + urlEncode(facets);
    std::string text, err;
    if (!mc263::dl::fetchText(url, "", cacheDir, 25, text, err)) return mc263::fail(std::move(err));
    return parseSearch(text);
}

[[nodiscard]] inline Result<std::vector<Version>> versions(std::string_view project,
                                                          std::string_view loader,
                                                          std::string_view gameVersion,
                                                          const fs::path& cacheDir) {
    std::string url = "https://api.modrinth.com/v2/project/" + urlEncode(std::string(project)) + "/version";
    std::string sep = "?";
    if (!loader.empty()) {
        const std::string arr = loader == "quilt" ? "[\"quilt\",\"fabric\"]"
                                                  : "[\"" + std::string(loader) + "\"]";
        url += sep + "loaders=" + urlEncode(arr);
        sep = "&";
    }
    if (!gameVersion.empty())
        url += sep + "game_versions=" + urlEncode("[\"" + std::string(gameVersion) + "\"]");
    std::string text, err;
    if (!mc263::dl::fetchText(url, "", cacheDir, 25, text, err)) return mc263::fail(std::move(err));
    return parseVersions(text);
}

[[nodiscard]] inline Result<Project> project(std::string_view idOrSlug, const fs::path& cacheDir) {
    const std::string url = "https://api.modrinth.com/v2/project/" + urlEncode(std::string(idOrSlug));
    std::string text, err;
    if (!mc263::dl::fetchText(url, "", cacheDir, 25, text, err)) return mc263::fail(std::move(err));
    auto jr = mc263::parseJson(text);
    if (!jr) return mc263::fail(jr.error());
    Project out;
    out.id = jstr(*jr, "id");
    out.slug = jstr(*jr, "slug");
    out.title = jstr(*jr, "title");
    out.projectType = jstr(*jr, "project_type");
    if (out.title.empty()) return mc263::fail("项目不存在或 API 拒绝访问");
    return out;
}

// 用文件 SHA1 反查它属于哪个版本（Modrinth 的 /version_file 端点）。
// 更新检查的第一步：本地 jar → 版本 → project → 该 project 的最新兼容版本。
[[nodiscard]] inline Result<Version> versionByHash(std::string_view sha1, const fs::path& cacheDir) {
    if (sha1.empty()) return mc263::fail("SHA1 为空");
    const std::string url =
        "https://api.modrinth.com/v2/version_file/" + std::string(sha1) + "?algorithm=sha1";
    std::string text, err;
    if (!mc263::dl::fetchText(url, "", cacheDir, 25, text, err)) return mc263::fail(std::move(err));
    auto jr = mc263::parseJson(text);
    if (!jr) return mc263::fail(jr.error());
    Version out = parseVersionObject(*jr);
    if (out.id.empty()) return mc263::fail("这个文件不在 Modrinth 上（或版本已被删除）");
    return out;
}

[[nodiscard]] inline Result<Version> versionById(std::string_view versionId, const fs::path& cacheDir) {
    const std::string url = "https://api.modrinth.com/v2/version/" + urlEncode(std::string(versionId));
    std::string text, err;
    if (!mc263::dl::fetchText(url, "", cacheDir, 25, text, err)) return mc263::fail(std::move(err));
    auto jr = mc263::parseJson(text);
    if (!jr) return mc263::fail(jr.error());
    Version out = parseVersionObject(*jr);
    if (out.id.empty()) return mc263::fail("版本不存在");
    return out;
}

inline std::string projectUrl(const Project& p) {
    if (!p.slug.empty()) return "https://modrinth.com/mod/" + p.slug;
    if (!p.id.empty()) return "https://modrinth.com/mod/" + p.id;
    return "https://modrinth.com/mods";
}

// 一条前置的解析结果：resolved 的能直接下载，manual 的要用户自己去网页下
struct DepItem {
    std::string projectId;
    std::string versionId;
    std::string versionNumber;
    std::string title;
    std::string fileName;   // 作者只给了文件名时用
    std::string url;        // 手动下载时打开的网页
    std::string reason;     // 为什么得手动下
    File file;              // resolved 时的主文件
};

struct DepPlan {
    std::vector<DepItem> resolved;
    std::vector<DepItem> manual;
};

// 广度优先把 required 前置补齐（optional / embedded / incompatible 跳过），最多 6 层。
// 拿不到项目信息、没有适配版本或没有主文件的，归到 manual 里，由界面提示手动下载。
[[nodiscard]] inline Result<DepPlan> resolveDependencies(const Version& root, std::string_view loader,
                                                        std::string_view gameVersion,
                                                        const fs::path& cacheDir) {
    DepPlan plan;
    std::vector<Dependency> queue = root.dependencies;
    std::set<std::string> seen;
    for (int depth = 0; depth < 6 && !queue.empty(); ++depth) {
        std::vector<Dependency> next;
        for (const Dependency& d : queue) {
            if (d.type != "required") continue;  // optional / embedded / incompatible 不装
            if (!d.projectId.empty() && !seen.insert(d.projectId).second) continue;  // 防环

            DepItem item;
            item.projectId = d.projectId;
            item.fileName = d.fileName;

            if (d.projectId.empty()) {
                item.title = d.fileName.empty() ? "未知前置" : d.fileName;
                item.reason = "Modrinth 上没有这个前置（作者只留了文件名）";
                item.url = "https://modrinth.com/mods?q=" + urlEncode(d.fileName);
                plan.manual.push_back(std::move(item));
                continue;
            }

            if (auto p = project(d.projectId, cacheDir); p) {
                item.title = p->title;
                item.url = projectUrl(*p);
            } else {
                item.title = d.projectId;
                item.url = "https://modrinth.com/mod/" + d.projectId;
            }

            Version v;
            std::string verr;
            bool got = false;
            if (!d.versionId.empty()) {
                auto byId = versionById(d.versionId, cacheDir);
                if (byId) { v = std::move(*byId); got = true; }
                else verr = byId.error();
            }
            if (!got) {
                auto list = versions(d.projectId, loader, gameVersion, cacheDir);
                if (list && !list->empty()) {
                    // 前置优先装正式版（Sodium 一类附加 Mod 对 Beta 的支持不一定齐全）
                    const auto rel = std::find_if(list->begin(), list->end(), [](const Version& x) {
                        return x.versionType.empty() || x.versionType == "release";
                    });
                    v = rel != list->end() ? *rel : list->front();
                    got = true;
                } else if (verr.empty()) {
                    verr = list.error();
                }
            }
            const File* f = got ? primaryFile(v) : nullptr;
            if (!f) {
                item.reason = got ? "没有可下载的主文件"
                                  : "没有适配 " + std::string(gameVersion) + "/" + std::string(loader) +
                                        " 的版本";
                plan.manual.push_back(std::move(item));
                continue;
            }

            item.versionId = v.id;
            item.versionNumber = v.number;
            item.file = *f;
            plan.resolved.push_back(std::move(item));

            for (const Dependency& nd : v.dependencies)
                if (nd.type == "required") next.push_back(nd);
        }
        queue.swap(next);
    }
    return plan;
}

}  // namespace mc263::modrinth
