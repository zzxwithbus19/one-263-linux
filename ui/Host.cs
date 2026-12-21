using System.Diagnostics;
using Avalonia.Media;

namespace Mc264.Launcher;

/// <summary>
/// 系统差异只在这一处：字体、打开文件 / 链接、发行版信息。
/// 页面里不要再直接写 xdg-open 或写死 Noto 字体，否则换个系统就哑了。
/// </summary>
internal static class Host
{
    public static bool IsWindows => OperatingSystem.IsWindows();
    public static bool IsMac => OperatingSystem.IsMacOS();
    public static bool IsLinux => OperatingSystem.IsLinux();

    /// <summary>
    /// 字体链。macOS 自带 SF Mono / PingFang，Linux 上才轮到 Noto / DejaVu；
    /// 列表按顺序回退，全都没有时 Avalonia 用系统默认字体兜底。
    /// </summary>
    public static readonly FontFamily Mono = new(IsWindows
        ? "Cascadia Mono, Consolas, monospace"
        : IsMac
            ? "SF Mono, Menlo, Monaco, monospace"
            : "Noto Sans Mono, DejaVu Sans Mono, monospace");

    public static readonly FontFamily Sans = new(IsWindows
        ? "Microsoft YaHei UI, Segoe UI, sans-serif"
        : IsMac
            ? "PingFang SC, SF Pro Text, Helvetica Neue, sans-serif"
            : "Noto Sans CJK SC, Noto Sans, DejaVu Sans, sans-serif");

    /// <summary>用系统默认程序打开路径或 URL（macOS: open，Linux: xdg-open）。</summary>
    public static void Open(string target)
    {
        if (string.IsNullOrWhiteSpace(target)) return;
        try
        {
            if (IsWindows)
            {
                // 资源管理器、浏览器和协议关联都交给 Windows shell。
                Process.Start(new ProcessStartInfo(target) { UseShellExecute = true });
                return;
            }
            var opener = IsMac ? "open" : "xdg-open";
            var psi = new ProcessStartInfo(opener) { UseShellExecute = false };
            psi.ArgumentList.Add(target);
            Process.Start(psi);
        }
        catch
        {
            // 系统没有对应打开器时静默失败，不该为这个弹错误
        }
    }

    /// <summary>macOS 的 sw_vers：ProductName / ProductVersion / BuildVersion。</summary>
    public static (string Name, string Version, string Build) MacSystem()
    {
        var name = Run("sw_vers", "-productName") ?? "macOS";
        var version = Run("sw_vers", "-productVersion") ?? "";
        var build = Run("sw_vers", "-buildVersion") ?? "";
        return (name, version, build);
    }

    /// <summary>跑一个短命令取 stdout；失败返回 null（探测类调用一律不抛）。</summary>
    public static string? Run(string file, params string[] args)
    {
        try
        {
            var psi = new ProcessStartInfo(file)
            {
                UseShellExecute = false,
                RedirectStandardOutput = true,
                RedirectStandardError = true,
            };
            foreach (var a in args) psi.ArgumentList.Add(a);
            using var p = Process.Start(psi);
            if (p is null) return null;
            var text = p.StandardOutput.ReadToEnd().Trim();
            p.WaitForExit(1500);
            return p.HasExited && p.ExitCode == 0 && text.Length > 0 ? text : null;
        }
        catch
        {
            return null;
        }
    }
}
