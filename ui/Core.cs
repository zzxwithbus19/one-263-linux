using System.Diagnostics;
using System.Text;
using System.Text.Json.Nodes;

namespace Mc264.Launcher;

public sealed class CoreException(string message) : Exception(message);

/// <summary>
/// C++ 核心后端（build/mc264-core）的客户端：每条命令一个子进程，按行读 JSON。
/// 这里不做任何 native 互操作；取消 = 杀进程树（连正在跑的 curl 一起）。
/// </summary>
public static class Core
{
    private static string? _bin;

    public static string Bin => _bin ??= FindBin();

    private static string FindBin()
    {
        var fileName = OperatingSystem.IsWindows() ? "mc264-core.exe" : "mc264-core";
        var cands = new List<string>();
        var env = Environment.GetEnvironmentVariable("MC264_CORE");
        if (!string.IsNullOrEmpty(env)) cands.Add(env);
        var baseDir = AppContext.BaseDirectory;
        cands.Add(Path.Combine(baseDir, fileName));
        cands.Add(Path.Combine(baseDir, "..", fileName));
        // 开发态：ui/bin/Debug/net11.0/ → 仓库根/build/
        cands.Add(Path.GetFullPath(Path.Combine(baseDir, "../../../../build", fileName)));
        foreach (var c in cands)
            if (File.Exists(c) && IsExecutable(c)) return c;
        foreach (var dir in (Environment.GetEnvironmentVariable("PATH") ?? "")
                     .Split(Path.PathSeparator, StringSplitOptions.RemoveEmptyEntries))
        {
            var p = Path.Combine(dir, fileName);
            if (File.Exists(p) && IsExecutable(p)) return p;
        }
        var build = OperatingSystem.IsWindows() ? "pwsh -File build-win.ps1" : "make core";
        throw new CoreException($"找不到 {fileName}：先在仓库根目录运行 {build}，或用 MC264_CORE=<路径> 指定。");
    }

    private static bool IsExecutable(string p)
    {
        if (OperatingSystem.IsWindows()) return true;
        return (File.GetUnixFileMode(p) &
               (UnixFileMode.UserExecute | UnixFileMode.GroupExecute | UnixFileMode.OtherExecute)) != 0;
    }

    /// <summary>跑一条命令：带 event 字段的行走 onEvent（进度 / 计划），最后一行作为结果返回。</summary>
    public static async Task<JsonNode> RunAsync(Action<JsonNode>? onEvent, CancellationToken ct, params string[] args)
    {
        var psi = new ProcessStartInfo
        {
            FileName = Bin,
            UseShellExecute = false,
            RedirectStandardOutput = true,
            RedirectStandardError = true,
            StandardOutputEncoding = Encoding.UTF8,
            StandardErrorEncoding = Encoding.UTF8,
        };
        foreach (var a in args) psi.ArgumentList.Add(a);

        using var p = new Process { StartInfo = psi };
        var err = new StringBuilder();
        p.ErrorDataReceived += (_, e) =>
        {
            if (e.Data is null) return;
            lock (err) err.AppendLine(e.Data);
        };
        p.Start();
        p.BeginErrorReadLine();

        JsonNode? result = null;
        var read = Task.Run(async () =>
        {
            string? line;
            while ((line = await p.StandardOutput.ReadLineAsync(ct)) is not null)
            {
                JsonNode? n;
                try { n = JsonNode.Parse(line); }
                catch { continue; }
                if (n is null) continue;
                if (n["event"] is not null) onEvent?.Invoke(n);
                else result = n;
            }
        }, ct);

        using var reg = ct.Register(() =>
        {
            try { if (!p.HasExited) p.Kill(entireProcessTree: true); }
            catch { /* 已经退了 */ }
        });
        try
        {
            await p.WaitForExitAsync(ct);
            await read;
        }
        catch (OperationCanceledException)
        {
            throw;
        }

        if (result is null)
        {
            string tail;
            lock (err) tail = err.ToString();
            if (tail.Length > 1500) tail = tail[^1500..];
            throw new CoreException($"mc264-core {args.FirstOrDefault()} 没有返回结果（exit {p.ExitCode}）\n{tail}");
        }
        return result;
    }

    public static bool Ok(JsonNode r) => r["ok"]?.GetValue<bool>() == false ? false : true;
    public static string Error(JsonNode r) => r["error"]?.ToString() ?? "未知错误";
}
