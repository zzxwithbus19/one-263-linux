// process.hpp -- Windows 的无 shell 子进程执行（POSIX 调用点保留原实现）
#pragma once

#include "fs_util.hpp"

#include <chrono>
#include <cstdint>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace mc264::proc {

struct Result {
    int exitCode = -1;
    bool timedOut = false;
    bool cancelled = false;
    std::string output;
    std::string error;
    bool ok() const { return exitCode == 0 && !timedOut && !cancelled && error.empty(); }
};

#ifdef _WIN32

inline std::wstring widen(std::string_view text) { return mc264::fsx::widenUtf8(text); }
inline std::string narrow(std::wstring_view text) { return mc264::fsx::narrowUtf8(text); }

// CreateProcessW 接收一整条命令行。这里按 CommandLineToArgvW / MSVC CRT 的规则
// 逐个参数引用，路径里的空格、引号和末尾反斜杠都不能直接拼接。
inline std::wstring quoteArg(std::wstring_view arg) {
    if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring_view::npos)
        return std::wstring(arg);
    std::wstring out = L"\"";
    std::size_t slashes = 0;
    for (wchar_t c : arg) {
        if (c == L'\\') { ++slashes; continue; }
        if (c == L'\"') {
            out.append(slashes * 2 + 1, L'\\');
            out.push_back(L'\"');
        } else {
            out.append(slashes, L'\\');
            out.push_back(c);
        }
        slashes = 0;
    }
    out.append(slashes * 2, L'\\');
    out.push_back(L'\"');
    return out;
}

inline std::wstring commandLine(const std::vector<std::string>& args) {
    std::wstring out;
    for (const auto& arg : args) {
        if (!out.empty()) out.push_back(L' ');
        out += quoteArg(widen(arg));
    }
    return out;
}

inline std::string lastError() {
    const DWORD code = GetLastError();
    LPVOID raw = nullptr;
    const DWORD n = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                                   FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, code, 0,
                                   reinterpret_cast<LPWSTR>(&raw), 0, nullptr);
    std::wstring msg = n && raw ? static_cast<LPCWSTR>(raw) : L"Windows 错误 " + std::to_wstring(code);
    if (raw) LocalFree(raw);
    while (!msg.empty() && (msg.back() == L'\r' || msg.back() == L'\n' || msg.back() == L' '))
        msg.pop_back();
    return narrow(msg);
}

// stdout / stderr 合并捕获；读线程防止管道写满。Job Object 保证取消或父进程
// 提前退出时，孙进程也不会继续持有管道，读线程因此能够可靠收尾。
inline Result run(const std::vector<std::string>& args, int timeoutSec = 0,
                  std::stop_token stop = {}) {
    Result result;
    if (args.empty()) { result.error = "空命令"; return result; }

    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE readPipe = nullptr, writePipe = nullptr;
    if (!CreatePipe(&readPipe, &writePipe, &sa, 0) ||
        !SetHandleInformation(readPipe, HANDLE_FLAG_INHERIT, 0)) {
        result.error = "创建进程输出管道失败: " + lastError();
        if (readPipe) CloseHandle(readPipe);
        if (writePipe) CloseHandle(writePipe);
        return result;
    }

    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    if (job) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation,
                                     &limits, sizeof(limits))) {
            CloseHandle(job);
            job = nullptr;
        }
    }

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = writePipe;
    si.hStdError = writePipe;
    PROCESS_INFORMATION pi{};
    std::wstring cmd = commandLine(args);
    const BOOL made = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE,
                                     CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, nullptr, &si, &pi);
    if (!made) {
        result.error = "无法启动 " + args.front() + ": " + lastError();
        CloseHandle(readPipe);
        CloseHandle(writePipe);
        if (job) CloseHandle(job);
        return result;
    }
    CloseHandle(writePipe);
    if (job && !AssignProcessToJobObject(job, pi.hProcess)) {
        // 某些受限环境不允许 Job：仍能运行，只是无法保证孙进程随 Job 收尾。
        CloseHandle(job);
        job = nullptr;
    }
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);

    std::thread reader([&] {
        char buf[4096];
        DWORD got = 0;
        while (ReadFile(readPipe, buf, sizeof(buf), &got, nullptr) && got)
            result.output.append(buf, got);
    });

    const auto deadline = timeoutSec > 0
        ? std::chrono::steady_clock::now() + std::chrono::seconds(timeoutSec)
        : std::chrono::steady_clock::time_point::max();
    while (WaitForSingleObject(pi.hProcess, 10) == WAIT_TIMEOUT) {
        if (stop.stop_requested()) {
            result.cancelled = true;
            if (job) TerminateJobObject(job, 1);
            else TerminateProcess(pi.hProcess, 1);
            break;
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            result.timedOut = true;
            if (job) TerminateJobObject(job, 1);
            else TerminateProcess(pi.hProcess, 1);
            break;
        }
    }
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 0;
    if (GetExitCodeProcess(pi.hProcess, &code)) result.exitCode = static_cast<int>(code);
    CloseHandle(pi.hProcess);
    // 正常退出后同样清掉可能残留的孙进程，避免它们占着输出管道。
    if (job) CloseHandle(job);
    reader.join();
    CloseHandle(readPipe);
    return result;
}

#endif
} // namespace mc264::proc
