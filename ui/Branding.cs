using Avalonia;
using Avalonia.Controls;
using Avalonia.Layout;
using Avalonia.Media;
using Avalonia.Media.Imaging;

namespace Mc264.Launcher;

/// <summary>
/// 顶栏的品牌位。
/// 目前是占位：按用户要求先用系统里（和 fastfetch 同源的）发行版图标 + 名称顶着，
/// 等正式品牌（名字 / 图标）定了再改这里；把 UseSystemBranding 改成 false 就回到内置的 mc264 四格标。
/// macOS 不显示品牌位（MainWindow 里不调用），只给 Linux 发行版用。
///
/// 图标本身是发行版包里的文件（Arch: filesystem / Debian: debconf / Fedora: fedora-logos），
/// Fedora 最小化之类可能没有，所以找不到图时按 os-release 的 ANSI_COLOR 画一个同色的首字母标，
/// 而不是掉回跟发行版无关的 mc264 标。
/// </summary>
public static class Branding
{
    private static readonly bool UseSystemBranding = true;

    private static bool _loaded;
    private static bool _hasOs;
    private static string _name = "mc264";
    private static Color _accent = App.Accent;
    private static Bitmap? _icon;

    public static Control Mark(double size)
    {
        if (!UseSystemBranding)
            return Fallback(size);

        Load();
        if (!_hasOs)
            return Fallback(size);

        // Windows 只显示版本文字（不要首字母方块）；macOS 万一被调用也只给文本
        if (Host.IsWindows || Host.IsMac)
            return Look.Text(_name, 16, bold: true);

        Control mark = _icon is not null ? Icon(_icon, size) : InitialMark(size);
        return Look.H(10, mark, Look.Text(_name, 16, bold: true));
    }

    // Windows 11 的内核版本仍是 10.0（OSDescription 会显示成 "Windows 10.0.26300"），
    // 改用注册表 DisplayVersion + build 号拼成 "Windows 11 26H2"。
    private static string WindowsName()
    {
        const string key = @"SOFTWARE\Microsoft\Windows NT\CurrentVersion";
        try
        {
            var buildText = Microsoft.Win32.Registry.GetValue($@"HKEY_LOCAL_MACHINE\{key}", "CurrentBuild", null)?.ToString();
            if (!int.TryParse(buildText, out var build))
                build = Environment.OSVersion.Version.Build;
            var product = build >= 22000 ? "Windows 11" : "Windows 10";
            var display = Microsoft.Win32.Registry.GetValue($@"HKEY_LOCAL_MACHINE\{key}", "DisplayVersion", null)?.ToString();
            if (string.IsNullOrWhiteSpace(display) && build >= 22000)
            {
                display = build switch
                {
                    >= 26300 => "26H2",
                    >= 26200 => "25H2",
                    >= 26100 => "24H2",
                    >= 22631 => "23H2",
                    >= 22621 => "22H2",
                    _ => "21H2",
                };
            }
            return string.IsNullOrWhiteSpace(display) ? product : $"{product} {display}";
        }
        catch
        {
            return System.Runtime.InteropServices.RuntimeInformation.OSDescription.Replace("Microsoft ", "");
        }
    }

    private static Control Icon(Bitmap icon, double size) => new Image
    {
        Source = icon,
        Width = size,
        Height = size,
        Stretch = Stretch.Uniform,
        VerticalAlignment = VerticalAlignment.Center,
    };

    private static Control InitialMark(double size)
    {
        var letter = new TextBlock
        {
            Text = _name.Length > 0 ? _name[..1].ToUpperInvariant() : "?",
            FontSize = size * 0.62,
            FontWeight = FontWeight.Bold,
            Foreground = Brushes.White,
            HorizontalAlignment = HorizontalAlignment.Center,
            VerticalAlignment = VerticalAlignment.Center,
        };
        return new Border
        {
            Width = size,
            Height = size,
            CornerRadius = new CornerRadius(size * 0.26),
            Background = new SolidColorBrush(_accent),
            Child = letter,
        };
    }

    private static void Load()
    {
        if (_loaded) return;
        _loaded = true;

        if (Host.IsWindows)
        {
            _hasOs = true;
            _name = WindowsName();
            _accent = App.Accent;
            return;
        }

        // macOS 没有 os-release：名字 / 版本查 sw_vers。
        // 系统图标是 .icns（Avalonia 的 Bitmap 读不了），所以直接走首字母标，颜色用系统强调色。
        if (Host.IsMac)
        {
            var (macName, macVersion, _) = Host.MacSystem();
            _hasOs = true;
            _name = string.IsNullOrWhiteSpace(macVersion) ? macName : $"{macName} {macVersion}";
            _accent = App.Accent;
            return;
        }

        // MC264_OS_ROOT 只给测试用：指到别的发行版 rootfs（例如挂载的 Debian/Arch 根）
        var root = Environment.GetEnvironmentVariable("MC264_OS_ROOT")?.TrimEnd('/') ?? "";
        var os = ReadOsRelease(root);
        if (os.Count == 0) return;

        var id = os.GetValueOrDefault("ID", "").Trim().ToLowerInvariant();
        var name = os.GetValueOrDefault("NAME", "");
        var version = os.GetValueOrDefault("VERSION_ID", "");
        if (string.IsNullOrWhiteSpace(name) && id.Length == 0) return;

        _hasOs = true;
        _accent = Accent(os, id);
        if (string.IsNullOrWhiteSpace(name)) name = id;
        _name = string.IsNullOrWhiteSpace(version) ? name : $"{name} {version}";

        if (id.Length == 0) return;

        // 只认 PNG（不引 Avalonia.Svg）；hicolor 各尺寸 + pixmaps 的常见命名都试一遍
        var candidates = new List<string>();
        var files = new[]
        {
            $"{id}-logo-icon.png", $"{id}-logo.png", $"{id}.png",
            $"{id}linux-logo.png",  // Arch: archlinux-logo.png
            $"distributor-logo-{id}.png", "distributor-logo.png",
        };
        foreach (var dir in new[] { "256x256", "128x128", "64x64", "48x48", "32x32" })
            foreach (var f in files)
                candidates.Add($"{root}/usr/share/icons/hicolor/{dir}/apps/{f}");
        foreach (var f in new[]
                 {
                     $"{id}-logo.png", $"{id}-logo-icon.png", $"{id}_logo_med.png",
                     $"{id}linux-logo.png", $"{id}-logo-small.png", $"{id}.png", "system-logo.png",
                 })
            candidates.Add($"{root}/usr/share/pixmaps/{f}");

        foreach (var path in candidates)
        {
            if (!File.Exists(path)) continue;
            try
            {
                _icon = new Bitmap(path);
                return;
            }
            catch
            {
                // 读不了就试下一个
            }
        }
    }

    // fastfetch 也是读 ANSI_COLOR（38;2;R;G;B）上色；没写就按发行版给个默认色
    private static Color Accent(Dictionary<string, string> os, string id)
    {
        var ansi = os.GetValueOrDefault("ANSI_COLOR", "");
        var parts = ansi.Split(';', StringSplitOptions.TrimEntries);
        if (parts.Length == 5 && parts[0] == "38" && parts[1] == "2" &&
            byte.TryParse(parts[2], out var r) && byte.TryParse(parts[3], out var g) &&
            byte.TryParse(parts[4], out var b))
            return Color.FromRgb(r, g, b);

        return id switch
        {
            "fedora" => Color.Parse("#294172"),
            "debian" => Color.Parse("#d70a53"),
            "arch" or "archarm" or "manjaro" or "endeavouros" or "garuda" => Color.Parse("#1793d1"),
            "ubuntu" or "linuxmint" or "pop" => Color.Parse("#e95420"),
            "opensuse" or "opensuse-tumbleweed" or "opensuse-leap" => Color.Parse("#73ba25"),
            _ => App.Accent,
        };
    }

    private static Dictionary<string, string> ReadOsRelease(string root)
    {
        var map = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
        string[] paths = [$"{root}/etc/os-release", $"{root}/usr/lib/os-release"];
        foreach (var path in paths)
        {
            if (!File.Exists(path)) continue;
            try
            {
                foreach (var line in File.ReadAllLines(path))
                {
                    var eq = line.IndexOf('=');
                    if (eq <= 0) continue;
                    var key = line[..eq].Trim();
                    var value = line[(eq + 1)..].Trim().Trim('"');
                    map[key] = value;
                }
                break;
            }
            catch
            {
                // 读不了就当没有
            }
        }
        return map;
    }

    // 连 os-release 都没有（或关掉占位）时的退路：原来的 mc264 四格标
    private static Control Fallback(double size) =>
        Look.H(10, SquareLogo(size), Look.Text("mc264", 16, bold: true));

    private static Control SquareLogo(double size)
    {
        var canvas = new Canvas { Width = size, Height = size };
        canvas.Children.Add(new Avalonia.Controls.Shapes.Rectangle
        {
            Width = size, Height = size, RadiusX = 6, RadiusY = 6,
            Fill = new SolidColorBrush(App.Accent),
        });
        var cell = size / 4.6;
        var gap = size / 10;
        for (var r = 0; r < 2; r++)
            for (var c = 0; c < 2; c++)
                canvas.Children.Add(new Avalonia.Controls.Shapes.Rectangle
                {
                    Width = cell, Height = cell, RadiusX = 1.2, RadiusY = 1.2,
                    Fill = new SolidColorBrush(App.OnAccent),
                    Margin = new Thickness(gap + c * (cell + gap / 2), gap + r * (cell + gap / 2), 0, 0),
                });
        return canvas;
    }
}
