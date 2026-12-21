using Avalonia;
using Avalonia.Controls;
using Avalonia.Media;
using Avalonia.Threading;
using System.Text.Json.Nodes;

namespace Mc264.Launcher;

/// <summary>支持页：启动器设置 + 兼容性检查 + 关于。</summary>
public sealed class SettingsPage : UserControl, IRefreshable
{
    private static readonly string[] Mirrors = ["official", "bmclapi", "custom"];
    private static readonly string[] MirrorNames = ["官方源（piston-meta）", "BMCLAPI 镜像", "自定义镜像 URL"];
    // Wayland / XWayland 是 Linux 的说法；macOS 上游戏走 Metal，不摆这两项
    private static readonly string[] Displays = Host.IsLinux ? ["auto", "wayland", "x11"] : ["auto"];
    private static readonly string[] DisplayNames = Host.IsLinux
        ? ["自动（让游戏自己选）", "Wayland 原生", "XWayland（X11）"]
        : ["自动（让游戏自己选）"];

    private readonly MainWindow _shell;
    private readonly TextBox _user = Look.Box("", "Player", null, 240);
    private readonly ComboBox _mirror = Look.Select(MirrorNames, 0, null, 220);
    private readonly TextBox _mirrorUrl = Look.Box("", "https://…", null, 320);
    private readonly Slider _jobs;
    private readonly TextBlock _jobsLabel = Look.Text("", 12, App.Ink2, mono: true);
    private readonly TextBox _lang = Look.Box("", "zh_cn（留空 = 跟随系统）", null, 240);
    private readonly ComboBox _display = Look.Select(DisplayNames, 0, null, 260);
    private readonly TextBox _javaPath = Look.Box("", "留空 = 自动探测", null, 320);
    private readonly TextBox _jvmArgs = Look.Box("", "-XX:+UseZGC  （空格分隔）", null, 320);
    private readonly PickList _checks = new();
    private readonly TextBlock _about = Look.Text("", 12, App.Ink2, mono: true);

    public SettingsPage(MainWindow shell)
    {
        _shell = shell;
        _jobs = Look.Range(1, 16, 10, v => _jobsLabel.Text = $"{v:0} 个并发", 200, 1);
        var save = Look.Btn("保存设置", () => _ = SaveAsync(), App.Accent);
        var check = Look.Btn("检查（含联网）", () => _ = CheckAsync(true));
        var checkLocal = Look.Btn("只查本机", () => _ = CheckAsync(false));
        var repo = Look.Btn("打开仓库主页", () => OpenUrl("https://github.com/zzxwithbus19/one-263-linux"));

        var settings = Look.Card(Look.V(10,
            Look.Label("玩家名"), _user,
            Look.Label("下载源"), Look.H(8, _mirror, _mirrorUrl),
            Look.Label("下载并发"), Look.H(8, _jobs, _jobsLabel),
            Look.Label("游戏语言"), _lang,
            Look.Label("游戏窗口后端"), _display,
            Look.Label("Java 路径"), _javaPath,
            Look.Label("额外 JVM 参数"), _jvmArgs,
            save));

        var checkCard = Look.Card(Look.V(8,
            Look.Label("兼容性检查"), Look.H(8, check, checkLocal), _checks));

        var aboutCard = Look.Card(Look.V(6,
            Look.Label("关于"), _about, repo));

        var leftCol = Look.V(12, settings, aboutCard);
        var right = new Grid { RowDefinitions = new RowDefinitions("*") };
        right.Children.Add(checkCard);
        var grid = new Grid { ColumnDefinitions = new ColumnDefinitions("*,480"), ColumnSpacing = 16 };
        var leftScroll = new ScrollViewer { Content = leftCol };
        grid.Children.Add(leftScroll);
        Grid.SetColumn(right, 1);
        grid.Children.Add(right);
        Content = grid;

        _mirror.SelectionChanged += (_, _) => _mirrorUrl.IsVisible = _mirror.SelectedIndex == 2;
        Store.Changed += Reload;
        Reload();
    }

    public void Refresh() => Reload();

    private void Reload()
    {
        var cfg = Store.Config;
        _user.Text = Store.S(cfg, "username");
        var mirror = Store.S(cfg, "mirror", "official");
        _mirror.SelectedIndex = mirror is "official" or "bmclapi" ? Mirrors.ToList().IndexOf(mirror) : 2;
        _mirrorUrl.Text = _mirror.SelectedIndex == 2 ? mirror : "";
        _mirrorUrl.IsVisible = _mirror.SelectedIndex == 2;
        _jobs.Value = Store.N(cfg, "jobs", 10);
        _jobsLabel.Text = $"{Store.N(cfg, "jobs", 10):0} 个并发";
        _lang.Text = Store.S(cfg, "language");
        _display.SelectedIndex = Math.Max(Displays.ToList().IndexOf(Store.S(cfg, "gameDisplay", "auto")), 0);
        _javaPath.Text = Store.S(cfg, "javaPath");
        _jvmArgs.Text = string.Join(' ', (cfg["extraJvmArgs"] as JsonArray ?? []).Select(a => a?.ToString() ?? ""));
        _about.Text =
            $"mc264 · C#（Avalonia）界面 + C++ 核心\n核心：{CorePath()}\n数据根：{Store.S(Store.Layout, "root")}\n" +
            $"运行时：.NET {Environment.Version} · {Store.S(Store.State, "arch")} · 物理 {Look.HumanSize(Store.N(Store.State, "memoryMb") * 1024 * 1024)}\n" +
            $"会话：{SessionNote()} · 下载源 {Store.S(cfg, "mirror", "official")}\n" +
            $"强调色：{App.AccentFrom}（#{App.Accent.R:X2}{App.Accent.G:X2}{App.Accent.B:X2}）";
    }

    /// <summary>核心路径：还没编出来时别抛，页面上写一行提示就够了（macOS 分支就这样先跑界面）。</summary>
    private static string CorePath()
    {
        try { return Core.Bin; }
        catch (CoreException)
        {
            return Host.IsWindows
                ? "未找到 mc264-core.exe（先运行 pwsh -File build-win.ps1，或设置 MC264_CORE）"
                : "未找到 mc264-core（先 make core，或 MC264_CORE=<路径>）";
        }
    }

    /// <summary>会话一行：macOS 是 Quartz，Linux 才分 Wayland / X11。</summary>
    private static string SessionNote()
    {
        if (Host.IsWindows) return "Windows · Win32";
        if (Host.IsMac)
        {
            var (_, version, build) = Host.MacSystem();
            return $"macOS {version}（Quartz）· {build}";
        }
        return $"{(Store.B(Store.State, "wayland") ? "Wayland" : "X11")}{(Store.B(Store.State, "niri") ? "（niri）" : "")}";
    }

    private async Task SaveAsync()
    {
        try
        {
            var mirror = _mirror.SelectedIndex switch
            {
                0 => "official",
                1 => "bmclapi",
                _ => (_mirrorUrl.Text ?? "").Trim(),
            };
            var args = (_jvmArgs.Text ?? "").Split(' ', StringSplitOptions.RemoveEmptyEntries);
            var arr = new JsonArray();
            foreach (var a in args) arr.Add(a);
            await Store.SetConfigAsync(new JsonObject
            {
                ["username"] = _user.Text ?? "",
                ["mirror"] = mirror.Length == 0 ? "official" : mirror,
                ["jobs"] = (int)_jobs.Value,
                ["language"] = (_lang.Text ?? "").Trim(),
                ["gameDisplay"] = Displays[Math.Max(_display.SelectedIndex, 0)],
                ["javaPath"] = (_javaPath.Text ?? "").Trim(),
                ["extraJvmArgs"] = arr,
            });
            _shell.SetStatus("设置已保存", App.Accent);
        }
        catch (Exception ex) { _shell.Fail("保存设置", ex); }
    }

    private async Task CheckAsync(bool network)
    {
        _shell.SetStatus(network ? "正在检查（会探一次官方源）…" : "正在检查本机…");
        try
        {
            var args = new List<string> { "check" };
            if (network) args.Add("--network");
            var r = await Core.RunAsync(null, CancellationToken.None, args.ToArray());
            if (!Core.Ok(r)) throw new CoreException(Core.Error(r));
            var rows = (r["items"] as JsonArray ?? []).OfType<JsonObject>()
                .Select(i => $"{(Store.B(i, "ok") ? "✓ " : "✗ ")}{Store.S(i, "name")}  —  {Store.S(i, "detail")}").ToList();
            Dispatcher.UIThread.Post(() => _checks.SetItems(rows));
            var bad = rows.Count(x => x.StartsWith("✗"));
            _shell.SetStatus(bad == 0 ? "兼容性检查全部通过" : $"兼容性检查：{bad} 项未通过", bad == 0 ? App.Accent : App.Amber);
        }
        catch (Exception ex) { _shell.Fail("兼容性检查", ex); }
    }

    private static void OpenUrl(string url) => Host.Open(url);   // macOS 走 open，Linux 走 xdg-open
}
