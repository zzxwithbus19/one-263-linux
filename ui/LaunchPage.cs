using Avalonia;
using Avalonia.Controls;
using Avalonia.Layout;
using Avalonia.Media;
using Avalonia.Threading;
using System.Diagnostics;
using System.Text;
using System.Text.Json.Nodes;

namespace Mc264.Launcher;

/// <summary>启动游戏页：版本 / Java / 内存 /（Linux 才有）显示方式 + 启动按钮 + 游戏日志。</summary>
public sealed class LaunchPage : UserControl, IRefreshable
{
    private readonly MainWindow _shell;
    private readonly ComboBox _version = Look.Select([], 0, null, 300);
    private readonly ComboBox _java = Look.Select([], 0, null, 300);

    // Wayland / XWayland 是 Linux 的说法；macOS 上只有「自动」（游戏自己挑 Metal）
    private static readonly string[] DisplayItems = Host.IsLinux
        ? ["自动（让游戏自己选）", "Wayland 原生", "XWayland（X11）"]
        : ["自动（让游戏自己选）"];

    private readonly ComboBox _display = Look.Select(DisplayItems, 0, null, 300);
    private readonly CheckBox _autoMem = Look.Check("自动（交给 JVM 按物理内存决定）", true);
    private readonly Slider _mem;
    private readonly TextBlock _memLabel = Look.Text("", 12, App.Ink2, mono: true);
    private readonly TextBox _user = Look.Box("", "Player", null, 300);
    private readonly Button _launch = Look.Btn("启动游戏", () => { }, App.Accent);
    private readonly Button _stop = Look.Btn("结束游戏", () => { }, App.Red);
    private readonly LogView _log = new("日志 · mc264");
    private readonly TextBlock _state = Look.Text("就绪", 12, App.Accent, mono: true);
    private readonly TextBlock _javaNote = Look.Text("", 12, App.Ink2);
    private Process? _game;
    private string _logPath = "";
    private bool _loading;

    public LaunchPage(MainWindow shell)
    {
        _shell = shell;
        _launch.FontSize = 16;
        _launch.Padding = new Thickness(0, 13, 0, 13);
        _launch.MinWidth = 200;
        _launch.HorizontalContentAlignment = HorizontalAlignment.Center;
        _stop.IsEnabled = false;
        _mem = Look.Range(1024, 16384, 4096, v =>
        {
            _memLabel.Text = $"{v:0} MB · 堆上限";
            if (!_loading) Save(new JsonObject { ["autoMemory"] = false, ["memoryMb"] = (int)v });
        }, 300, 256);

        Build();
        _stop.IsEnabled = Store.GameRunning;
        _state.Text = Store.GameRunning ? "运行中……" : "就绪";
        Store.Changed += Reload;
        Reload();
    }

    private void Build()
    {
        var cards = new List<Control>
        {
            Card("版本", _version),
            Card("Java", Look.V(4, _java, _javaNote)),
            Card("内存", Look.V(6, _autoMem, Look.H(8, _mem, _memLabel))),
        };
        // Wayland / XWayland 是 Linux 的选项；macOS 上整块「显示方式」卡片不显示
        if (Host.IsLinux)
            cards.Add(Card("显示方式", Look.V(8, _display, _user)));
        cards.Add(Look.H(10, _launch, _stop, _state));
        var left = Look.V(12, cards.ToArray());

        var grid = new Grid
        {
            ColumnDefinitions = new ColumnDefinitions("*,400"),
            ColumnSpacing = 16,
        };
        grid.Children.Add(left);
        Grid.SetColumn(_log, 1);
        grid.Children.Add(_log);
        Content = grid;

        _version.SelectionChanged += (_, _) =>
        {
            if (_loading) return;
            Save(new JsonObject { ["version"] = SelectedVersionId() });
        };
        _java.SelectionChanged += (_, _) =>
        {
            if (_loading) return;
            var path = _java.SelectedIndex <= 0 ? "" : Store.S(Store.Javas.ElementAtOrDefault(_java.SelectedIndex - 1), "path");
            Save(new JsonObject { ["javaPath"] = path });
        };
        _display.SelectionChanged += (_, _) =>
        {
            if (_loading) return;
            Save(new JsonObject { ["gameDisplay"] = DisplayValue(_display.SelectedIndex) });
        };
        _autoMem.IsCheckedChanged += (_, _) =>
        {
            var auto = _autoMem.IsChecked == true;
            _mem.IsEnabled = !auto;
            if (!_loading) Save(new JsonObject { ["autoMemory"] = auto });
        };
        _user.TextChanged += (_, _) =>
        {
            if (!_loading) Save(new JsonObject { ["username"] = _user.Text ?? "" });
        };
        _launch.Click += (_, _) => _ = OnLaunchAsync();
        _stop.Click += (_, _) => StopGame();
    }

    private static Border Card(string title, Control body) => Look.Card(
        new StackPanel { Spacing = 6, Children = { Look.Label(title), body } });

    private static string DisplayValue(int idx) => idx switch { 1 => "wayland", 2 => "x11", _ => "auto" };

    private string SelectedVersionId()
    {
        var id = _version.SelectedItem?.ToString() ?? "";
        return id.EndsWith("（未下载）") ? id[..^5] : id;
    }

    public void Refresh()
    {
        if (!_loading) Reload();
    }

    private void Reload()
    {
        _loading = true;
        try
        {
            var cfg = Store.Config;
            // 版本：本地有的 + 配置里指向但还没下的
            var ids = Store.Versions.OfType<JsonObject>().Select(v => Store.S(v, "id")).ToList();
            var current = Store.CurrentVersionId;
            var shown = new List<string>(ids);
            if (!shown.Contains(current)) shown.Insert(0, current + "（未下载）");
            var sel = shown.IndexOf(shown.FirstOrDefault(x => x == current || x == current + "（未下载）") ?? "");
            _version.ItemsSource = shown;
            _version.SelectedIndex = sel < 0 ? 0 : sel;

            // Java：第一项"自动"，后面是探测到的运行时
            var javas = Store.Javas.OfType<JsonObject>().ToList();
            var items = new List<string>();
            var auto = javas.FirstOrDefault(j => Store.B(j, "valid"));
            items.Add(auto is null ? "自动（没有探测到可用的 Java）" : $"自动 · {Store.S(auto, "version")}  ({Store.S(auto, "source")})");
            var pick = 0;
            var cfgJava = Store.S(cfg, "javaPath");
            foreach (var j in javas)
            {
                var p = Store.S(j, "path");
                if (p == cfgJava) pick = items.Count;
                items.Add($"{Store.S(j, "version")}  {p}{(Store.B(j, "valid") ? "" : "  (不可用)")}");
            }
            if (items.Count == 1 && !string.IsNullOrEmpty(cfgJava)) { items.Add(cfgJava); pick = 1; }
            _java.ItemsSource = items;
            _java.SelectedIndex = pick;
            var need = Store.N(Store.State, "requiredJava", 21);
            _javaNote.Text = auto is null
                ? $"没有可用的 Java，当前版本需要 >= {need:0}"
                : $"探测到 {javas.Count} 个运行时 · 当前版本需要 Java >= {need:0}" +
                  (Store.N(auto, "major") >= need ? " · 达标" : " · 不达标");

            var autoMem = Store.B(cfg, "autoMemory", true);
            _autoMem.IsChecked = autoMem;
            _mem.IsEnabled = !autoMem;
            var memMb = Store.N(cfg, "memoryMb", 4096);
            _mem.Maximum = Math.Min(16384, Math.Max(2048, Store.N(Store.State, "memoryMb", 8192) / 2));
            _mem.Value = memMb;
            _memLabel.Text = autoMem ? "自动" : $"{memMb:0} MB · 堆上限";
            var display = Store.S(cfg, "gameDisplay", "auto") switch { "wayland" => 1, "x11" => 2, _ => 0 };
            _display.SelectedIndex = Math.Min(display, DisplayItems.Length - 1);
            _user.Text = Store.S(cfg, "username");
        }
        finally
        {
            _loading = false;
        }
    }

    private void Save(JsonObject patch)
    {
        _ = SaveAsync(patch);
    }

    private async Task SaveAsync(JsonObject patch)
    {
        // 状态还没读回来（核心没编好 / 起不来）就别写：控件回填会在布局阶段补触发一次选中变化，
        // 那时把空状态写回去只会得到一条"保存失败"的红字，还会盖掉真正的错误
        if (!Store.Ready) return;
        // 值和现状一样就别写盘、也别起子进程（选中项在布局阶段回填时会触发一次）
        var same = patch.All(kv =>
        {
            var cur = Store.Config[kv.Key];
            var want = kv.Value;
            if (cur is null || want is null) return cur is null && want is null;
            return cur.ToJsonString() == want.ToJsonString();
        });
        if (same) return;
        try { await Store.SetConfigAsync(patch); }
        catch (Exception ex) { _shell.Fail("保存设置", ex); }
    }

    private async Task OnLaunchAsync()
    {
        if (_game is { HasExited: false })
        {
            _shell.SetStatus("游戏已经在运行", App.Amber);
            return;
        }
        _launch.IsEnabled = false;
        try
        {
            await Store.SetConfigAsync(new JsonObject
            {
                ["version"] = SelectedVersionId(),
                ["javaPath"] = _java.SelectedIndex <= 0 ? "" : Store.S(Store.Javas.ElementAtOrDefault(_java.SelectedIndex - 1), "path"),
                ["autoMemory"] = _autoMem.IsChecked == true,
                ["memoryMb"] = (int)_mem.Value,
                ["username"] = _user.Text ?? "",
                ["gameDisplay"] = DisplayValue(_display.SelectedIndex),
            });
            _log.Clear();
            var r = await Core.RunAsync(null, CancellationToken.None, "prepare-launch");
            foreach (var n in (r["notices"] as JsonArray ?? [])) _log.Append(n?.ToString() ?? "");
            if (!Core.Ok(r))
            {
                var msg = Core.Error(r);
                _log.Append(msg);
                _shell.SetStatus(msg, App.Red);
                if (Store.B(r, "gate"))
                    _log.Append("提示：没有达标的 Java。到「下载游戏」页重装一次（会带上 Mojang 运行时），或在「支持」页填 Java 路径。");
                return;
            }
            StartGame(r);
        }
        catch (Exception ex)
        {
            _log.Append(ex.Message);
            _shell.Fail("启动", ex);
        }
        finally
        {
            _launch.IsEnabled = true;
        }
    }

    private void StartGame(JsonNode plan)
    {
        var argv = (plan["argv"] as JsonArray ?? []).Select(a => a?.ToString() ?? "").Where(s => s.Length > 0).ToList();
        if (argv.Count == 0) { _shell.SetStatus("启动参数为空", App.Red); return; }
        var psi = new ProcessStartInfo(argv[0])
        {
            UseShellExecute = false,
            RedirectStandardOutput = true,
            RedirectStandardError = true,
            StandardOutputEncoding = Encoding.UTF8,
            StandardErrorEncoding = Encoding.UTF8,
            WorkingDirectory = Store.S(plan, "workDir"),
        };
        foreach (var a in argv.Skip(1)) psi.ArgumentList.Add(a);
        var display = Store.S(plan, "gameDisplay");
        if (display is "wayland" or "x11") psi.Environment["SDL_VIDEO_DRIVER"] = display;

        _logPath = Store.S(plan, "logPath");
        if (_logPath.Length > 0)
        {
            try
            {
                File.WriteAllText(_logPath,
                    $"== {DateTime.Now:yyyy-MM-dd HH:mm:ss} ==\nJava: {argv[0]}\n主类: {Store.S(plan, "mainClass")}\n参数: {argv.Count} 个\n\n");
            }
            catch { /* 日志落不了盘不影响启动 */ }
        }
        _log.Append("Java: " + argv[0]);
        _log.Append("主类: " + Store.S(plan, "mainClass") + $" · classpath 参数 {argv.Count} 个");
        if (display is "wayland" or "x11") _log.Append("游戏显示后端：SDL_VIDEO_DRIVER=" + display);
        if (_logPath.Length > 0) _log.Append("日志: " + _logPath);

        var p = new Process { StartInfo = psi, EnableRaisingEvents = true };
        p.OutputDataReceived += (_, e) => { if (e.Data is not null) Append(e.Data); };
        p.ErrorDataReceived += (_, e) => { if (e.Data is not null) Append(e.Data); };
        // Exited 在后台线程触发；直接改控件会抛异常，状态就卡在「运行中」
        p.Exited += (_, _) => Dispatcher.UIThread.Post(() => _ = OnGameExitedAsync(p.ExitCode));
        try { p.Start(); }
        catch (Exception ex) { _log.Append("启动失败: " + ex.Message); _shell.Fail("启动", ex); return; }
        p.BeginOutputReadLine();
        p.BeginErrorReadLine();
        _game = p;
        SetRunning(true, "运行中……");
        _shell.SetStatus("游戏运行中 · " + Store.CurrentVersionId, App.Accent);
    }

    private void Append(string line)
    {
        _log.Append(line);
        if (_logPath.Length == 0) return;
        try { File.AppendAllText(_logPath, line + "\n"); }
        catch { /* 忽略写日志失败 */ }
    }

    private void StopGame()
    {
        try { _game?.Kill(entireProcessTree: true); }
        catch (Exception ex) { _shell.Fail("结束游戏", ex); }
    }

    /// <summary>进程起停的唯一出口：按钮、文字、底栏指示都从这里改。</summary>
    private void SetRunning(bool on, string? state = null)
    {
        Store.GameRunning = on;
        _stop.IsEnabled = on;
        _state.Text = state ?? (on ? "运行中……" : "就绪");
        Store.Notify();
    }

    private async Task OnGameExitedAsync(int code)
    {
        SetRunning(false, $"game exited ({code})");
        _log.Append($"game exited ({code})");
        _shell.SetStatus($"游戏已退出（{code}）", code == 0 ? App.Accent : App.Red);
        try
        {
            var r = await Core.RunAsync(null, CancellationToken.None, "finish-launch", _logPath, code.ToString());
            if (Store.N(r, "removed") > 0) _log.Append($"已清理 {Store.N(r, "removed"):0} 个旧日志（最多保留 10 个）");
            if (r["reportText"] is JsonValue rt && rt.TryGetValue(out string? text))
            {
                _log.Append("崩溃摘要：");
                _log.Append(text);
                _shell.SetStatus("游戏异常退出，崩溃摘要见日志 / " + Store.S(r, "report"), App.Red);
            }
        }
        catch (Exception ex)
        {
            _shell.Fail("收尾", ex);
        }
        finally
        {
            SetRunning(false, $"game exited ({code})");
        }
    }
}
