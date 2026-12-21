// mini_zip.hpp -- 零第三方依赖的 ZIP32 读写（payload 一律 STORED）
//
// 设计取舍：
//   * 构建器写出的 game.zip 全部使用 STORED（不压缩），因此启动器不需要任何
//     解压库，也不必链接 zlib —— 单文件 ELF 可以扔到任意 Linux 发行版上跑。
//   * 构建器需要读取官方/Maven 下载的 jar（DEFLATE 压缩）来提取 .so 时，
//     以 -DMC264_WITH_ZLIB 编译并链接 -lz，即可额外支持 method=8。
//   * 用 central directory 的 external attributes 高 16 位保存 unix 权限，
//     解压后 chmod，保证内嵌 runtime/bin/java 可执行。
//
// C++26, POSIX, header-only。失败一律走 Status / Result<T>（见 result.hpp）。
#pragma once

#include "fs_util.hpp"
#include "result.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <utility>
#include <vector>

#ifdef MC264_WITH_ZLIB
#include <zlib.h>
#elif defined(_WIN32)
#define MC264_WITH_MINIZ
#include "third_party/miniz/miniz.h"
#endif

namespace mc264 {
namespace zip {

namespace fs = std::filesystem;

inline int seekFile(FILE* f, std::int64_t offset, int origin) {
#ifdef _WIN32
    return ::_fseeki64(f, offset, origin);
#else
    return ::fseeko(f, static_cast<std::int64_t>(offset), origin);
#endif
}
inline std::int64_t tellFile(FILE* f) {
#ifdef _WIN32
    return static_cast<std::int64_t>(::_ftelli64(f));
#else
    return static_cast<std::int64_t>(::ftello(f));
#endif
}

// ---------------------------------------------------------------- CRC32 ----
// 编译期建表：旧版用 static bool ready 懒填充，多线程首次调用会数据竞争。
consteval std::array<std::uint32_t, 256> makeCrcTable() {
    std::array<std::uint32_t, 256> t{};
    for (std::uint32_t i = 0; i < 256; ++i) {
        std::uint32_t c = i;
        for (int k = 0; k < 8; ++k) c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
        t[i] = c;
    }
    return t;
}
inline constexpr auto kCrcTable = makeCrcTable();

inline std::uint32_t crc32(const std::uint8_t* data, std::size_t len, std::uint32_t init = 0) {
    std::uint32_t c = init ^ 0xFFFFFFFFu;
    for (std::size_t i = 0; i < len; ++i) c = kCrcTable[(c ^ data[i]) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

// 对整个文件（或文件中的一个区域）算 CRC32，流式读取，不占内存。
[[nodiscard]] inline Result<std::uint32_t> crc32Region(FILE* f, std::uint64_t base,
                                                       std::uint64_t len) {
    if (seekFile(f, static_cast<std::int64_t>(base), SEEK_SET) != 0) return mc264::fail("seek 失败");
    std::uint32_t c = 0;
    std::vector<std::uint8_t> buf(1 << 20);
    std::uint64_t left = len;
    while (left > 0) {
        const std::size_t want = static_cast<std::size_t>(std::min<std::uint64_t>(left, buf.size()));
        const std::size_t got = std::fread(buf.data(), 1, want, f);
        if (got == 0) return mc264::fail("读取中断（payload 不完整？）");
        c = crc32(buf.data(), got, c);
        left -= got;
    }
    return c;
}

// ------------------------------------------------------- little endian ----
inline void put16(std::ostream& o, std::uint16_t v) {
    std::uint8_t b[2] = {static_cast<std::uint8_t>(v), static_cast<std::uint8_t>(v >> 8)};
    o.write(reinterpret_cast<const char*>(b), 2);
}
inline void put32(std::ostream& o, std::uint32_t v) {
    std::uint8_t b[4] = {static_cast<std::uint8_t>(v), static_cast<std::uint8_t>(v >> 8),
                         static_cast<std::uint8_t>(v >> 16), static_cast<std::uint8_t>(v >> 24)};
    o.write(reinterpret_cast<const char*>(b), 4);
}
inline std::uint16_t get16(const std::uint8_t* p) {
    return static_cast<std::uint16_t>(p[0] | (p[1] << 8));
}
inline std::uint32_t get32(const std::uint8_t* p) {
    return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
}

struct Entry {
    std::string name;      // zip 内路径，'/' 分隔
    std::uint16_t method = 0;   // 0=STORED, 8=DEFLATE
    std::uint32_t crc = 0;
    std::uint64_t csize = 0;
    std::uint64_t usize = 0;
    std::uint64_t localOff = 0; // 相对 zip 起点
    std::uint32_t unixMode = 0100644;
};

// DOS 时间/日期（zip 规范要求，取构建时刻）。localtime_r 避免多线程共享静态 tm。
inline std::pair<std::uint16_t, std::uint16_t> dosDateTime() {
    const std::time_t t = std::time(nullptr);
    std::tm lt{};
    if (!mc264::fsx::localTime(t, lt)) return {std::uint16_t{0}, std::uint16_t{0x0021}}; // 1980-01-01
    const auto tm = static_cast<std::uint16_t>((lt.tm_hour << 11) | (lt.tm_min << 5) |
                                              (lt.tm_sec / 2));
    const auto dt = static_cast<std::uint16_t>(((lt.tm_year + 1900 - 1980) << 9) |
                                              ((lt.tm_mon + 1) << 5) | lt.tm_mday);
    return {tm, dt};
}

// ------------------------------------------------------------- ZipWriter ----
class Writer {
public:
    [[nodiscard]] Status open(const fs::path& path) {
        std::error_code ec;
        fs::create_directories(path.parent_path(), ec);
        out_.open(path, std::ios::binary | std::ios::trunc);
        if (!out_) return mc264::fail("无法创建 " + mc264::fsx::toUtf8(path));
        path_ = path;
        pos_ = 0;
        entries_.clear();
        return {};
    }

    // 从磁盘文件添加一个条目（STORED）。arcName 必须是 / 分隔的相对路径。
    [[nodiscard]] Status addFile(std::string_view arcName, const fs::path& src, std::uint32_t unixMode) {
        std::ifstream in(src, std::ios::binary);
        if (!in) return mc264::fail("无法读取 " + mc264::fsx::toUtf8(src));
        in.seekg(0, std::ios::end);
        const std::streamoff sz = in.tellg();
        in.seekg(0);
        if (sz < 0) return mc264::fail("无法获取大小 " + mc264::fsx::toUtf8(src));
        const auto size = static_cast<std::uint64_t>(sz);
        if (size > 0xFFFFFFFFull || pos_ > 0xFFFFFFFFull || entries_.size() >= 65535)
            return mc264::fail("ZIP32 容量超限（单文件 >4GB / 条目 >65535），请拆分 payload");

        // 边读边写并计算 CRC，避免把大文件读进内存
        std::vector<std::uint8_t> buf(1 << 20);
        std::uint32_t crc = 0;
        std::uint64_t left = size;
        while (left > 0) {
            const std::size_t want = static_cast<std::size_t>(std::min<std::uint64_t>(left, buf.size()));
            in.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(want));
            const std::size_t got = static_cast<std::size_t>(in.gcount());
            if (got == 0) return mc264::fail("读取中断 " + mc264::fsx::toUtf8(src));
            crc = crc32(buf.data(), got, crc);
            left -= got;
        }

        const auto [mtime, mdate] = dosDateTime();
        Entry e;
        e.name = std::string(arcName);
        e.method = 0;
        e.crc = crc;
        e.csize = e.usize = size;
        e.localOff = pos_;
        e.unixMode = unixMode;

        const std::uint16_t flags = 0x0800; // UTF-8 文件名
        put32(out_, 0x04034b50);            // local file header
        put16(out_, 20);                    // version needed
        put16(out_, flags);
        put16(out_, 0);                     // method = STORED
        put16(out_, mtime);
        put16(out_, mdate);
        put32(out_, crc);
        put32(out_, static_cast<std::uint32_t>(size));
        put32(out_, static_cast<std::uint32_t>(size));
        put16(out_, static_cast<std::uint16_t>(e.name.size()));
        put16(out_, 0);                     // extra len
        out_.write(e.name.data(), static_cast<std::streamsize>(e.name.size()));
        pos_ += 30 + e.name.size();

        in.clear();
        in.seekg(0);
        left = size;
        while (left > 0) {
            const std::size_t want = static_cast<std::size_t>(std::min<std::uint64_t>(left, buf.size()));
            in.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(want));
            const std::size_t got = static_cast<std::size_t>(in.gcount());
            if (got == 0) return mc264::fail("二次读取中断 " + mc264::fsx::toUtf8(src));
            out_.write(reinterpret_cast<const char*>(buf.data()), static_cast<std::streamsize>(got));
            pos_ += got;
            left -= got;
        }
        entries_.push_back(std::move(e));
        return {};
    }

    // 通用条目写入：data 为原始内容，stored 为实际落盘字节（method=8 时是压缩结果）
    [[nodiscard]] Status addEntry(std::string_view arcName, std::span<const std::uint8_t> data,
                                  std::uint32_t unixMode, std::uint16_t method,
                                  std::span<const std::uint8_t> stored) {
        if (data.size() > 0xFFFFFFFFull || stored.size() > 0xFFFFFFFFull ||
            pos_ > 0xFFFFFFFFull || entries_.size() >= 65535)
            return mc264::fail("ZIP32 容量超限（单文件 >4GB / 条目 >65535）");
        const std::uint32_t crc = crc32(data.data(), data.size());
        const auto [mtime, mdate] = dosDateTime();
        Entry e;
        e.name = std::string(arcName);
        e.method = method;
        e.crc = crc;
        e.csize = stored.size();
        e.usize = data.size();
        e.localOff = pos_;
        e.unixMode = unixMode;

        put32(out_, 0x04034b50);
        put16(out_, 20);
        put16(out_, 0x0800);
        put16(out_, method);
        put16(out_, mtime);
        put16(out_, mdate);
        put32(out_, crc);
        put32(out_, static_cast<std::uint32_t>(stored.size()));
        put32(out_, static_cast<std::uint32_t>(data.size()));
        put16(out_, static_cast<std::uint16_t>(e.name.size()));
        put16(out_, 0);
        out_.write(e.name.data(), static_cast<std::streamsize>(e.name.size()));
        if (!stored.empty())
            out_.write(reinterpret_cast<const char*>(stored.data()),
                       static_cast<std::streamsize>(stored.size()));
        pos_ += 30 + e.name.size() + stored.size();
        entries_.push_back(std::move(e));
        return {};
    }

    // 写入 config.json 等小文本（STORED）
    [[nodiscard]] Status addBytes(std::string_view arcName, std::string_view data,
                                  std::uint32_t unixMode) {
        const std::vector<std::uint8_t> raw(data.begin(), data.end());
        return addEntry(arcName, raw, unixMode, 0, raw);
    }

#ifdef MC264_WITH_ZLIB
    // 重写 jar 时使用：DEFLATE 压缩，压缩反而变大时自动退回 STORED
    [[nodiscard]] Status addBytesDeflate(std::string_view arcName,
                                         std::span<const std::uint8_t> data,
                                         std::uint32_t unixMode) {
        std::vector<std::uint8_t> comp;
        if (auto r = deflateRaw(data, comp); !r) return r;
        if (comp.size() >= data.size()) return addEntry(arcName, data, unixMode, 0, data);
        return addEntry(arcName, data, unixMode, 8, comp);
    }

    [[nodiscard]] static Status deflateRaw(std::span<const std::uint8_t> in,
                                           std::vector<std::uint8_t>& out) {
        z_stream zs{};
        if (deflateInit2(&zs, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -MAX_WBITS, 8,
                         Z_DEFAULT_STRATEGY) != Z_OK)
            return mc264::fail("deflateInit2 失败");
        out.resize(deflateBound(&zs, static_cast<uLong>(in.size())));
        zs.next_in = const_cast<Bytef*>(in.data());
        zs.avail_in = static_cast<uInt>(in.size());
        zs.next_out = out.data();
        zs.avail_out = static_cast<uInt>(out.size());
        const int rc = deflate(&zs, Z_FINISH);
        const uLong produced = zs.total_out;
        deflateEnd(&zs);
        if (rc != Z_STREAM_END)
            return mc264::fail("raw deflate 压缩失败 (" + std::to_string(rc) + ")");
        out.resize(static_cast<std::size_t>(produced));
        return {};
    }
#endif

    [[nodiscard]] Status finish() {
        const std::uint64_t cdStart = pos_;
        for (const Entry& e : entries_) {
            const auto [mtime, mdate] = dosDateTime();
            put32(out_, 0x02014b50);       // central directory header
            put16(out_, 0x0314);           // made by: UNIX, zip 2.0
            put16(out_, 20);               // needed
            put16(out_, 0x0800);
            put16(out_, e.method);
            put16(out_, mtime);
            put16(out_, mdate);
            put32(out_, e.crc);
            put32(out_, static_cast<std::uint32_t>(e.csize));
            put32(out_, static_cast<std::uint32_t>(e.usize));
            put16(out_, static_cast<std::uint16_t>(e.name.size()));
            put16(out_, 0);                // extra
            put16(out_, 0);                // comment
            put16(out_, 0);                // disk start
            put16(out_, 0);                // internal attrs
            put32(out_, e.unixMode << 16); // external attrs: unix mode
            put32(out_, static_cast<std::uint32_t>(e.localOff));
            out_.write(e.name.data(), static_cast<std::streamsize>(e.name.size()));
            pos_ += 46 + e.name.size();
        }
        const std::uint64_t cdSize = pos_ - cdStart;
        if (cdSize > 0xFFFFFFFFull || cdStart > 0xFFFFFFFFull)
            return mc264::fail("central directory 超出 ZIP32 范围");
        put32(out_, 0x06054b50); // EOCD
        put16(out_, 0);
        put16(out_, 0);
        put16(out_, static_cast<std::uint16_t>(entries_.size()));
        put16(out_, static_cast<std::uint16_t>(entries_.size()));
        put32(out_, static_cast<std::uint32_t>(cdSize));
        put32(out_, static_cast<std::uint32_t>(cdStart));
        put16(out_, 0);
        pos_ += 22;
        out_.flush();
        if (!out_) return mc264::fail("写 ZIP 失败");
        out_.close();
        return {};
    }

    std::uint64_t bytesWritten() const { return pos_; }
    const std::vector<Entry>& entries() const { return entries_; }

private:
    std::ofstream out_;
    fs::path path_;
    std::uint64_t pos_ = 0;
    std::vector<Entry> entries_;
};

// ------------------------------------------------------------ ZipArchive ----
// 可从普通 zip 文件读，也可从「自身 ELF 尾部的一片区域」读（base 偏移）。
// 持有 FILE* 并负责 fclose，因此禁止拷贝（旧版隐式可拷贝 → 二次 fclose）。
class Archive {
public:
    Archive() = default;
    ~Archive() { close(); }

    Archive(const Archive&) = delete;
    Archive& operator=(const Archive&) = delete;
    Archive(Archive&& other) noexcept { swap(other); }
    Archive& operator=(Archive&& other) noexcept {
        if (this != &other) { close(); swap(other); }
        return *this;
    }

    [[nodiscard]] Status openFile(const fs::path& path) {
#ifdef _WIN32
        FILE* f = ::_wfopen(path.c_str(), L"rb");
#else
        FILE* f = std::fopen(mc264::fsx::toUtf8(path).c_str(), "rb");
#endif
        if (!f) return mc264::fail("无法打开 " + mc264::fsx::toUtf8(path));
        if (seekFile(f, 0, SEEK_END) != 0) { std::fclose(f); return mc264::fail("seek 失败"); }
        const std::int64_t sz = tellFile(f);
        if (sz < 0) { std::fclose(f); return mc264::fail("无法取大小"); }
        own_ = true;
        f_ = f;
        // 解析失败时自己关掉刚打开的句柄，保持“失败即已清理”的不变量
        if (auto r = parse(0, static_cast<std::uint64_t>(sz)); !r) { close(); return r; }
        return {};
    }

    // f 由调用方持有；base/size 描述 zip 在文件中的区域
    [[nodiscard]] Status openRegion(FILE* f, std::uint64_t base, std::uint64_t size) {
        close();
        own_ = false;
        f_ = f;
        return parse(base, size);
    }

    void close() {
        if (own_ && f_) std::fclose(f_);
        f_ = nullptr;
        own_ = false;
    }

    const std::vector<Entry>& entries() const { return entries_; }

    // 解出单个条目到内存。method=8 需要 MC264_WITH_ZLIB。
    [[nodiscard]] Result<std::vector<std::uint8_t>> read(const Entry& e) const {
        if (!f_) return mc264::fail("archive 未打开");
        if (seekFile(f_, static_cast<std::int64_t>(base_ + e.localOff), SEEK_SET) != 0)
            return mc264::fail("定位 local header 失败");
        std::uint8_t lh[30];
        if (std::fread(lh, 1, 30, f_) != 30 || get32(lh) != 0x04034b50)
            return mc264::fail("local header 损坏: " + e.name);
        const std::uint16_t nameLen = get16(lh + 26), extraLen = get16(lh + 28);
        if (seekFile(f_, static_cast<std::int64_t>(nameLen + extraLen), SEEK_CUR) != 0)
            return mc264::fail("跳过文件名失败");
        std::vector<std::uint8_t> comp(static_cast<std::size_t>(e.csize));
        if (e.csize > 0 &&
            std::fread(comp.data(), 1, static_cast<std::size_t>(e.csize), f_) != e.csize)
            return mc264::fail("读取压缩数据失败: " + e.name);

        std::vector<std::uint8_t> out;
        if (e.method == 0) {
            out.assign(comp.begin(), comp.end());
        } else if (e.method == 8) {
#if defined(MC264_WITH_ZLIB) || defined(MC264_WITH_MINIZ)
            if (auto r = inflateRaw(comp, e.usize, out); !r)
                return mc264::fail("解压 " + e.name + " 失败: " + r.error());
#else
            return mc264::fail("该条目为 DEFLATE 压缩，但本程序未启用解压后端: " + e.name);
#endif
        } else {
            return mc264::fail("不支持的 ZIP method " + std::to_string(e.method) + ": " + e.name);
        }
        if (out.size() != e.usize) return mc264::fail("解压后大小不符: " + e.name);
        if (crc32(out.data(), out.size()) != e.crc) return mc264::fail("CRC 校验失败: " + e.name);
        return out;
    }

    // 解压全部条目。cb(done, total, name) 用于进度输出。
    [[nodiscard]] Status extractAll(
        const fs::path& dest,
        const std::function<void(std::size_t, std::size_t, const std::string&)>& cb = {}) const {
        std::error_code ec;
        fs::create_directories(dest, ec);
        std::size_t done = 0;
        for (const Entry& e : entries_) {
            if (!safeName(e.name)) return mc264::fail("zip 内含非法路径: " + e.name);
            const fs::path target = dest / mc264::fsx::fromUtf8(e.name);
            if (!e.name.empty() && e.name.back() == '/') {
                fs::create_directories(target, ec);
                ++done;
                continue;
            }
            fs::create_directories(target.parent_path(), ec);
            auto data = read(e);
            if (!data) return mc264::fail(data.error());
            {
                std::ofstream o(target, std::ios::binary | std::ios::trunc);
                if (!o) return mc264::fail("无法写 " + mc264::fsx::toUtf8(target));
                if (!data->empty())
                    o.write(reinterpret_cast<const char*>(data->data()),
                            static_cast<std::streamsize>(data->size()));
                o.flush();
                if (!o) return mc264::fail("写文件失败 " + mc264::fsx::toUtf8(target));
            }
            std::uint32_t mode = (e.unixMode & 0777);
            if (mode == 0) mode = 0644;
            mc264::fsx::setMode(target, mode);
            ++done;
            if (cb) cb(done, entries_.size(), e.name);
        }
        return {};
    }

private:
    static bool safeName(std::string_view n) {
        if (n.empty() || n[0] == '/' || n.find('\\') != std::string_view::npos) return false;
        if (n.find(':') != std::string_view::npos && n.size() > 1 && n[1] == ':') return false;
        std::size_t i = 0;
        while (i <= n.size()) {
            const std::size_t j = n.find('/', i);
            const std::string_view part = n.substr(i, j == std::string_view::npos ? j : j - i);
            if (part == "..") return false;
            if (j == std::string_view::npos) break;
            i = j + 1;
        }
        return true;
    }

    void swap(Archive& other) noexcept {
        std::swap(f_, other.f_);
        std::swap(own_, other.own_);
        std::swap(base_, other.base_);
        std::swap(size_, other.size_);
        entries_.swap(other.entries_);
    }

    [[nodiscard]] Status parse(std::uint64_t base, std::uint64_t size) {
        base_ = base;
        size_ = size;
        entries_.clear();
        if (size < 22) return mc264::fail("ZIP 区域太小");
        const std::uint64_t scan = std::min<std::uint64_t>(size, 65557 + 22);
        const std::uint64_t start = size - scan;
        std::vector<std::uint8_t> tail(static_cast<std::size_t>(scan));
        if (seekFile(f_, static_cast<std::int64_t>(base + start), SEEK_SET) != 0 ||
            std::fread(tail.data(), 1, tail.size(), f_) != tail.size())
            return mc264::fail("读取 ZIP 尾部失败");
        std::int64_t eocd = -1;
        for (std::int64_t i = static_cast<std::int64_t>(tail.size()) - 22; i >= 0; --i) {
            if (get32(tail.data() + i) == 0x06054b50 &&
                get16(tail.data() + i + 20) == static_cast<std::uint16_t>(tail.size() - i - 22)) {
                eocd = i;
                break;
            }
        }
        if (eocd < 0) return mc264::fail("找不到 ZIP EOCD（payload 损坏或 trailer 偏移错误）");
        const std::uint8_t* p = tail.data() + eocd;
        const std::uint16_t total = get16(p + 10);
        const std::uint32_t cdSize = get32(p + 12);
        const std::uint32_t cdOff = get32(p + 16);
        if (total == 0xFFFF || cdSize == 0xFFFFFFFFu || cdOff == 0xFFFFFFFFu)
            return mc264::fail("暂不支持 ZIP64");
        if (static_cast<std::uint64_t>(cdOff) + cdSize > size)
            return mc264::fail("central directory 越界");
        std::vector<std::uint8_t> cd(cdSize);
        if (cdSize > 0 && (seekFile(f_, static_cast<std::int64_t>(base + cdOff), SEEK_SET) != 0 ||
                           std::fread(cd.data(), 1, cdSize, f_) != cdSize))
            return mc264::fail("读取 central directory 失败");
        std::size_t off = 0;
        for (std::uint16_t i = 0; i < total; ++i) {
            if (off + 46 > cd.size() || get32(cd.data() + off) != 0x02014b50)
                return mc264::fail("central directory 条目损坏");
            const std::uint8_t* q = cd.data() + off;
            Entry e;
            e.method = get16(q + 10);
            e.crc = get32(q + 16);
            e.csize = get32(q + 20);
            e.usize = get32(q + 24);
            const std::uint16_t nl = get16(q + 28), xl = get16(q + 30), cl = get16(q + 32);
            e.unixMode = get32(q + 38) >> 16;
            e.localOff = get32(q + 42);
            if (off + 46 + nl + xl + cl > cd.size())
                return mc264::fail("central directory 截断");
            e.name.assign(reinterpret_cast<const char*>(q + 46), nl);
            entries_.push_back(std::move(e));
            off += 46 + nl + xl + cl;
        }
        return {};
    }

#if defined(MC264_WITH_ZLIB) || defined(MC264_WITH_MINIZ)
    [[nodiscard]] static Status inflateRaw(std::span<const std::uint8_t> in,
                                           std::uint64_t expected,
                                           std::vector<std::uint8_t>& out) {
        out.assign(static_cast<std::size_t>(expected), 0);
        if (expected == 0) return {};
#ifdef MC264_WITH_ZLIB
        z_stream zs{};
        if (inflateInit2(&zs, -MAX_WBITS) != Z_OK) return mc264::fail("inflateInit2 失败");
        zs.next_in = const_cast<Bytef*>(in.data());
        zs.avail_in = static_cast<uInt>(in.size());
        zs.next_out = out.data();
        zs.avail_out = static_cast<uInt>(out.size());
        const int rc = inflate(&zs, Z_FINISH);
        inflateEnd(&zs);
        if (rc != Z_STREAM_END)
            return mc264::fail("raw deflate 解压失败 (" + std::to_string(rc) + ")");
#else
        const std::size_t got = tinfl_decompress_mem_to_mem(
            out.data(), out.size(), in.data(), in.size(), 0);
        if (got == TINFL_DECOMPRESS_MEM_TO_MEM_FAILED || got != out.size())
            return mc264::fail("raw deflate 解压失败");
#endif
        return {};
    }
#endif

    FILE* f_ = nullptr;
    bool own_ = false;
    std::uint64_t base_ = 0, size_ = 0;
    std::vector<Entry> entries_;
};

} // namespace zip
} // namespace mc264
