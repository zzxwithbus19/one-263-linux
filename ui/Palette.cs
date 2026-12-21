using System.Diagnostics;
using System.Globalization;
using Avalonia.Media;

namespace Mc264.Launcher;

/// <summary>
/// 强调色按 C++ 版（mc264_qt.cpp applyPalette）的同一套来源自动识别，不再写死一个绿：
///   1. MC264_PALETTE 指定的色板文件
///   2. Noctalia / nyxuri 的 Material You 色板（~/.cache/…/palette.toml）
///   3. 系统强调色：macOS 的 AppleHighlightColor / AppleAccentColor、
///      KDE 的 kdeglobals、GNOME 的 gsettings accent-color
///   4. 都没有就退到默认蓝
/// 只取色板里的 primary（M3 的强调色）；底色仍是界面自己的深色。
/// </summary>
internal sealed record ThemePick(string Kind, string Detail, Color? Primary);

internal static class ThemeProbe
{
    private static readonly Color Fallback = Color.Parse("#5b9dff");

    // GNOME 的 accent-color 是名字，不是色值
    private static readonly Dictionary<string, string> GnomeAccents = new()
    {
        ["blue"] = "#3584e4",
        ["teal"] = "#2190a4",
        ["green"] = "#3a944a",
        ["yellow"] = "#c88800",
        ["orange"] = "#ed5b00",
        ["red"] = "#e62d42",
        ["pink"] = "#d56199",
        ["purple"] = "#9141ac",
        ["slate"] = "#6f8396",
    };

    public static Color Default => Fallback;

    public static ThemePick Detect()
    {
        foreach (var path in Candidates())
        {
            var primary = ReadTomlPrimary(path);
            if (primary is not null) return new("palette", path, primary);
        }
        if (OperatingSystem.IsWindows() && WindowsAccent() is { } windows)
            return new("windows", "系统强调色", windows);
        // macOS：系统设置 → 外观 → 强调色（Nyxuri 之类色板在上一步已经先命中了）
        if (Host.IsMac)
            return MacAccent() is { } mac ? new("macos", "系统强调色", mac) : new("fallback", "默认蓝", null);

        if (KdeAccent() is { } kde) return new("kde", "kdeglobals", kde);
        if (GnomeAccent() is { } gnome) return new("gnome", "gsettings accent-color", gnome);
        return new("fallback", "默认蓝", null);
    }

    private static IEnumerable<string> Candidates()
    {
        var forced = Environment.GetEnvironmentVariable("MC264_PALETTE");
        if (!string.IsNullOrWhiteSpace(forced)) yield return forced;

        var home = Environment.GetFolderPath(Environment.SpecialFolder.UserProfile);
        var cache = Env("XDG_CACHE_HOME") ?? Path.Combine(home, ".cache");
        var cfg = Env("XDG_CONFIG_HOME") ?? Path.Combine(home, ".config");
        yield return Path.Combine(cache, "nyxuri", "palette.toml");
        yield return Path.Combine(cache, "noctalia", "palette.toml");
        yield return Path.Combine(cfg, "noctalia", "palette.toml");
    }

    private static Color? ReadTomlPrimary(string path)
    {
        try
        {
            if (!File.Exists(path)) return null;
            string? primary = null, background = null, onSurface = null;
            foreach (var raw in File.ReadLines(path))
            {
                var line = raw.Trim();
                if (line.Length == 0 || line[0] == '#' || line[0] == '[') continue;
                var eq = line.IndexOf('=');
                if (eq <= 0) continue;
                var key = line[..eq].Trim().ToLowerInvariant();
                var val = line[(eq + 1)..].Trim().Trim('"', '\'');
                if (!IsHex(val)) continue;
                switch (key)
                {
                    case "primary": primary = val; break;
                    case "background": background = val; break;
                    case "on_surface": onSurface = val; break;
                }
            }
            // 跟 C++ 的 valid() 一致：背景 / 正文 / 强调色齐了才算数
            return primary is null || background is null || onSurface is null
                ? null
                : Color.Parse(primary);
        }
        catch
        {
            return null;
        }
    }

    // macOS 的强调色在 ~/Library/Preferences/.GlobalPreferences.plist：
    //   AppleHighlightColor = "0.968627 0.831373 1.000000 Purple"（0..1 浮点，最准）
    //   AppleAccentColor    = -1 多彩 / 0 红 / 1 橙 / 2 黄 / 3 绿 / 4 蓝 / 5 紫 / 6 粉 / 7 石墨
    // 两个都没设过就是默认蓝。
    private static Color? MacAccent()
    {
        var highlight = Host.Run("defaults", "read", "-g", "AppleHighlightColor");
        if (highlight is not null)
        {
            var parts = highlight.Split(' ', StringSplitOptions.RemoveEmptyEntries);
            if (parts.Length >= 3 &&
                double.TryParse(parts[0], NumberStyles.Float, CultureInfo.InvariantCulture, out var r) &&
                double.TryParse(parts[1], NumberStyles.Float, CultureInfo.InvariantCulture, out var g) &&
                double.TryParse(parts[2], NumberStyles.Float, CultureInfo.InvariantCulture, out var b))
                return Color.FromRgb(Channel(r), Channel(g), Channel(b));
        }
        if (Host.Run("defaults", "read", "-g", "AppleAccentColor") is { } idx &&
            int.TryParse(idx.Trim(), out var i) && MacAccents.TryGetValue(i, out var hex))
            return Color.Parse(hex);
        return Color.Parse("#007aff");
    }

    // DWM AccentColor 是 0xAABBGGRR；系统未开启颜色同步时读不到，退回默认蓝。
    [System.Runtime.Versioning.SupportedOSPlatform("windows")]
    private static Color? WindowsAccent()
    {
        try
        {
            if (Microsoft.Win32.Registry.GetValue(
                    @"HKEY_CURRENT_USER\Software\Microsoft\Windows\DWM", "AccentColor", null) is not int abgr)
                return null;
            return Color.FromRgb((byte)abgr, (byte)(abgr >> 8), (byte)(abgr >> 16));
        }
        catch
        {
            return null;
        }
    }

    private static byte Channel(double v) => (byte)Math.Round(Math.Clamp(v, 0, 1) * 255);

    private static readonly Dictionary<int, string> MacAccents = new()
    {
        [-1] = "#007aff", // 多彩（默认）
        [0] = "#ff5257",  // 红
        [1] = "#f7821b",  // 橙
        [2] = "#ffc600",  // 黄
        [3] = "#62ba46",  // 绿
        [4] = "#007aff",  // 蓝
        [5] = "#a550a7",  // 紫
        [6] = "#f74f9e",  // 粉
        [7] = "#8c8c8c",  // 石墨
    };

    // KDE 6 写在 [General] AccentColor=，老配色方案在 [Colors:Selection] BackgroundNormal=
    private static Color? KdeAccent()
    {
        var cfg = Env("XDG_CONFIG_HOME") ?? Path.Combine(
            Environment.GetFolderPath(Environment.SpecialFolder.UserProfile), ".config");
        var path = Path.Combine(cfg, "kdeglobals");
        try
        {
            if (!File.Exists(path)) return null;
            string section = "";
            string? accent = null, selection = null;
            foreach (var raw in File.ReadLines(path))
            {
                var line = raw.Trim();
                if (line.StartsWith('[') && line.EndsWith(']'))
                {
                    section = line[1..^1].Trim();
                    continue;
                }
                var eq = line.IndexOf('=');
                if (eq <= 0) continue;
                var key = line[..eq].Trim();
                var val = line[(eq + 1)..].Trim();
                if (section.Equals("General", StringComparison.OrdinalIgnoreCase) &&
                    key.Equals("AccentColor", StringComparison.OrdinalIgnoreCase))
                    accent = val;
                else if (section.Equals("Colors:Selection", StringComparison.OrdinalIgnoreCase) &&
                         key.Equals("BackgroundNormal", StringComparison.OrdinalIgnoreCase))
                    selection = val;
            }
            return Rgb(accent) ?? Rgb(selection);
        }
        catch
        {
            return null;
        }
    }

    private static Color? GnomeAccent()
    {
        var desktop = (Env("XDG_CURRENT_DESKTOP") ?? "").ToLowerInvariant();
        if (desktop.Length == 0 || !(desktop.Contains("gnome") || desktop.Contains("ubuntu") ||
                                     desktop.Contains("budgie") || desktop.Contains("unity")))
            return null;
        try
        {
            var psi = new ProcessStartInfo("gsettings")
            {
                RedirectStandardOutput = true,
                RedirectStandardError = true,
                UseShellExecute = false,
            };
            psi.ArgumentList.Add("get");
            psi.ArgumentList.Add("org.gnome.desktop.interface");
            psi.ArgumentList.Add("accent-color");
            using var p = Process.Start(psi);
            if (p is null) return null;
            var text = p.StandardOutput.ReadToEnd().Trim().Trim('\'', '"');
            p.WaitForExit(1500);
            return GnomeAccents.TryGetValue(text, out var hex) ? Color.Parse(hex) : null;
        }
        catch
        {
            return null;
        }
    }

    private static Color? Rgb(string? text)
    {
        if (string.IsNullOrWhiteSpace(text)) return null;
        var parts = text.Split(',', StringSplitOptions.TrimEntries);
        if (parts.Length < 3) return null;
        return byte.TryParse(parts[0], NumberStyles.Integer, CultureInfo.InvariantCulture, out var r) &&
               byte.TryParse(parts[1], NumberStyles.Integer, CultureInfo.InvariantCulture, out var g) &&
               byte.TryParse(parts[2], NumberStyles.Integer, CultureInfo.InvariantCulture, out var b)
            ? Color.FromRgb(r, g, b)
            : null;
    }

    private static bool IsHex(string s)
    {
        if (s.Length != 7 || s[0] != '#') return false;
        for (var i = 1; i < 7; i++)
            if (!Uri.IsHexDigit(s[i])) return false;
        return true;
    }

    private static string? Env(string name)
    {
        var v = Environment.GetEnvironmentVariable(name);
        return string.IsNullOrWhiteSpace(v) ? null : v;
    }
}
