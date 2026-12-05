using Avalonia;
using Avalonia.Controls;
using Avalonia.Layout;
using Avalonia.Media;
using Avalonia.Threading;
using System.Text.Json.Nodes;

namespace Mc263.Launcher;

/// <summary>下载游戏页：拉版本清单 → 选版本（可选加载器）→ 下载 / 安装，带进度与日志。</summary>
public sealed class DownloadPage : UserControl, IRefreshable
{
    private readonly MainWindow _shell;
    private readonly CheckBox _snap = Look.Check("包含快照", false);
    private readonly ComboBox _loader = Look.Select(["不加加载器（原版）", "Fabric", "Quilt", "NeoForge"], 0, null, 200);
    private readonly ComboBox _loaderVer = Look.Select([], 0, null, 220);
    private readonly PickList _list = new();
    private readonly Button _fetch = Look.Btn("获取版本列表", () => { });
    private readonly Button _install = Look.Btn("下载并安装", () => { }, App.Accent);
    private readonly Button _cancel = Look.Btn("取消", () => { }, App.Red);
    private readonly ProgressBar _bar = Look.Progress();
    private readonly TextBlock _pct = Look.Text("", 12, App.Ink2, mono: true);
    private readonly Grid _progRow;
    private readonly LogView _log = new("下载日志");
    private List<string> _versions = [];
    private CancellationTokenSource? _cts;
    private bool _busy;
    private string _lastStage = "";

    public DownloadPage(MainWindow shell)
    {
        _shell = shell;
        _progRow = Look.ProgressRow(_bar, _pct);
        _progRow.IsVisible = false;
        _cancel.IsEnabled = false;
        _install.IsEnabled = false;
        _loaderVer.IsEnabled = false;
        Build();
        _fetch.Click += (_, _) => _ = FetchAsync();
        _install.Click += (_, _) => _ = InstallAsync();
        _cancel.Click += (_, _) => _cts?.Cancel();
        _snap.IsCheckedChanged += (_, _) => _ = FetchAsync();
        _loader.SelectionChanged += (_, _) => _ = LoaderChangedAsync();
        _list.Selected += _ => UpdateHint();
    }

    private void Build()
    {
        var top = Look.Card(Look.H(12, _fetch, _snap, Look.Label("加载器"), _loader, _loaderVer, _install, _cancel), 12);
        var right = new Grid { RowDefinitions = new RowDefinitions("Auto,*") };
        right.Children.Add(_progRow);
        var logWrap = new Grid();
        logWrap.Children.Add(_log);
        Grid.SetRow(logWrap, 1);
        right.Children.Add(logWrap);

        // 版本名很短，列表不用占太宽；日志是看下载过程的主区域，给剩下的全部
        var grid = new Grid { ColumnDefinitions = new ColumnDefinitions("320,*"), ColumnSpacing = 16 };
        grid.Children.Add(_list);
        Grid.SetColumn(right, 1);
        grid.Children.Add(right);
        var root = new Grid { RowDefinitions = new RowDefinitions("Auto,12,*") };
        root.Children.Add(top);
        Grid.SetRow(grid, 2);
        root.Children.Add(grid);
        Content = root;
    }

    public void Refresh()
    {
        if (!_busy && _versions.Count == 0) _ = FetchAsync();
    }

    private string SelectedVersion => _list.SelectedText.Split(' ')[0];

    private string Loader => _loader.SelectedIndex switch { 1 => "fabric", 2 => "quilt", 3 => "neoforge", _ => "" };

    private void UpdateHint()
    {
        _install.IsEnabled = !_busy && _list.SelectedIndex >= 0;
    }

    private void SetBusy(bool on)
    {
        _busy = on;
        _install.IsEnabled = !on && _list.SelectedIndex >= 0;
        _fetch.IsEnabled = !on;
        _loader.IsEnabled = !on;
        _cancel.IsEnabled = on;
        _progRow.IsVisible = on;
    }

    private async Task FetchAsync()
    {
        if (_busy) return;
        _fetch.IsEnabled = false;
        _shell.SetStatus("正在获取版本清单…");
        try
        {
            var args = new List<string> { "online", "--limit", "80" };
            if (_snap.IsChecked == true) args.Add("--snapshots");
            var r = await Core.RunAsync(null, CancellationToken.None, args.ToArray());
            if (!Core.Ok(r)) throw new CoreException(Core.Error(r));
            _versions = (r["versions"] as JsonArray ?? []).Select(v => v?.ToString() ?? "").ToList();
            var current = Store.S(Store.Config, "version");
            var sel = _versions.FindIndex(v => v == current);
            Dispatcher.UIThread.Post(() => _list.SetItems(_versions, sel));
            _shell.SetStatus($"版本清单 {_versions.Count} 项（源：{Store.S(Store.Config, "mirror", "official")}）");
            UpdateHint();
        }
        catch (Exception ex)
        {
            _shell.Fail("获取版本清单", ex);
        }
        finally
        {
            _fetch.IsEnabled = true;
        }
    }

    private async Task LoaderChangedAsync()
    {
        var loader = Loader;
        _loaderVer.ItemsSource = null;
        _loaderVer.IsEnabled = false;
        if (loader.Length == 0) return;
        _loaderVer.ItemsSource = new List<string> { "（读取中…）" };
        _loaderVer.SelectedIndex = 0;
        try
        {
            var r = await Core.RunAsync(null, CancellationToken.None, "loader-versions", loader);
            if (!Core.Ok(r)) throw new CoreException(Core.Error(r));
            var list = (r["versions"] as JsonArray ?? []).OfType<JsonObject>().ToList();
            var items = list.Select(v => Store.S(v, "version") + (Store.B(v, "stable") ? "  (stable)" : "")).ToList();
            var installed = Store.S(r, "installed");
            var pick = list.FindIndex(v => Store.S(v, "version") == installed);
            if (pick < 0) pick = list.FindIndex(v => Store.B(v, "stable"));
            Dispatcher.UIThread.Post(() =>
            {
                _loaderVer.ItemsSource = items;
                _loaderVer.SelectedIndex = System.Math.Max(pick, 0);
                _loaderVer.IsEnabled = true;
            });
        }
        catch (Exception ex)
        {
            _shell.Fail("获取加载器版本", ex);
        }
    }

    private void OnProgress(JsonNode p)
    {
        var done = Store.N(p, "done");
        var total = Store.N(p, "total");
        var stage = Store.S(p, "stage");
        var ok = Store.B(p, "ok", true);
        Dispatcher.UIThread.Post(() =>
        {
            if (total > 0)
            {
                _bar.Value = done / total * 100;
                _pct.Text = $"{stage}  {done:0}/{total:0}";
            }
            else
            {
                _pct.Text = stage;
            }
        });
        // 阶段切换 / 失败 / 收尾才写日志，别把日志刷成瀑布
        var label = Store.S(p, "label");
        if (stage != _lastStage || !ok || stage is "summary" or "version" || total == 0)
        {
            _lastStage = stage;
            _log.Append($"[{stage}] {label}{(Store.S(p, "note").Length > 0 ? " · " + Store.S(p, "note") : "")}");
        }
    }

    private async Task InstallAsync()
    {
        if (_busy) return;
        var version = SelectedVersion;
        if (version.Length == 0) return;
        var loader = Loader;
        var loaderVer = loader.Length == 0 || _loaderVer.SelectedIndex < 0 || _loaderVer.SelectedItem is null
            ? "" : _loaderVer.SelectedItem.ToString()!.Split(' ')[0];
        SetBusy(true);
        _cts = new CancellationTokenSource();
        _bar.Value = 0;
        _log.Clear();
        _log.Append($"安装 {version}{(loader.Length > 0 ? "+" + loader : "")}（JVM/资源缺失会一并补齐）");
        _shell.SetStatus($"正在下载 {version} …", App.Blue);
        try
        {
            var args = new List<string> { "install", version };
            if (loader.Length > 0) { args.Add("--loader"); args.Add(loader); }
            if (loaderVer.Length > 0) { args.Add("--loader-version"); args.Add(loaderVer); }
            var r = await Core.RunAsync(OnProgress, _cts.Token, args.ToArray());
            if (!Core.Ok(r)) throw new CoreException(Core.Error(r));
            _bar.Value = 100;
            _pct.Text = "完成";
            _log.Append($"完成：新下载 {Store.N(r, "downloaded"):0} · 已有 {Store.N(r, "cached"):0} · 失败 {Store.N(r, "failed"):0}");
            _shell.SetStatus($"{Store.S(r, "version")} 已就绪", App.Accent);
            await Store.RefreshAsync();
        }
        catch (OperationCanceledException)
        {
            _log.Append("已取消");
            _pct.Text = "已取消";
            _shell.SetStatus("下载已取消", App.Amber);
        }
        catch (Exception ex)
        {
            _log.Append(ex.Message);
            _shell.Fail("下载", ex);
        }
        finally
        {
            SetBusy(false);
            UpdateHint();
        }
    }
}
