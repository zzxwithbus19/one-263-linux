using Avalonia;
using Avalonia.Controls;
using Avalonia.Media;
using Avalonia.Threading;
using System.Text.Json.Nodes;

namespace Mc264.Launcher;

/// <summary>版本管理页：本地版本列表 → 设为当前 / 校验补全 / 叠加 Fabric·Quilt / 删除（进回收站）。</summary>
public sealed class VersionsPage : UserControl, IRefreshable
{
    private readonly MainWindow _shell;
    private readonly PickList _list = new();
    private readonly Button _setCurrent = Look.Btn("设为当前", () => { }, App.Accent);
    private readonly Button _verify = Look.Btn("校验并补全文件", () => { });
    private readonly Button _delete = Look.Btn("移到回收站", () => { }, App.Red);
    private readonly ComboBox _loader = Look.Select(["Fabric", "Quilt", "NeoForge"], 0, null, 130);
    private readonly ComboBox _loaderVer = Look.Select([], 0, null, 200);
    private readonly Button _addLoader = Look.Btn("安装加载器", () => { });
    private readonly ProgressBar _bar = Look.Progress();
    private readonly TextBlock _pct = Look.Text("", 12, App.Ink2, mono: true);
    private readonly Grid _progRow;
    private readonly LogView _log = new("版本操作日志");
    private readonly TextBlock _summary = Look.Text("", 12, App.Ink2, mono: true);
    private List<JsonObject> _versions = [];
    private CancellationTokenSource? _cts;
    private bool _busy;

    public VersionsPage(MainWindow shell)
    {
        _shell = shell;
        _loaderVer.IsEnabled = false;
        _progRow = Look.ProgressRow(_bar, _pct);
        _progRow.IsVisible = false;
        Build();
        Store.Changed += Reload;
        _setCurrent.Click += (_, _) => _ = SetCurrentAsync();
        _verify.Click += (_, _) => _ = RunOnSelected("verify");
        _delete.Click += (_, _) => _ = DeleteAsync();
        _addLoader.Click += (_, _) => _ = RunOnSelected("loader");
        _loader.SelectionChanged += (_, _) => _ = LoadLoaderVersionsAsync();
        _list.Selected += _ => UpdateButtons();
        _ = LoadLoaderVersionsAsync();
    }

    private void Build()
    {
        var buttons = Look.H(10, _setCurrent, _verify, _delete);
        var left = new Grid { RowDefinitions = new RowDefinitions("Auto,10,*,Auto,8") };
        left.Children.Add(_summary);
        Grid.SetRow(_list, 2);
        left.Children.Add(_list);
        Grid.SetRow(buttons, 3);
        left.Children.Add(buttons);

        var loaderCard = Look.Card(Look.V(8,
            Look.Label("加载器（装到选中的原版版本上）"),
            Look.H(10, _loader, _loaderVer),
            _addLoader));
        var right = new Grid { RowDefinitions = new RowDefinitions("Auto,12,Auto,12,*") };
        right.Children.Add(loaderCard);
        Grid.SetRow(_progRow, 2);
        right.Children.Add(_progRow);
        Grid.SetRow(_log, 4);
        right.Children.Add(_log);

        var grid = new Grid { ColumnDefinitions = new ColumnDefinitions("*,420"), ColumnSpacing = 16 };
        grid.Children.Add(left);
        Grid.SetColumn(right, 1);
        grid.Children.Add(right);
        Content = grid;
    }

    public void Refresh() => Reload();

    private string SelectedId => _list.SelectedIndex >= 0 && _list.SelectedIndex < _versions.Count ? Store.S(_versions[_list.SelectedIndex], "id") : "";

    private string SelectedBase => _list.SelectedIndex >= 0 && _list.SelectedIndex < _versions.Count ? Store.S(_versions[_list.SelectedIndex], "base") : "";

    private string SelectedLoader => _list.SelectedIndex >= 0 && _list.SelectedIndex < _versions.Count ? Store.S(_versions[_list.SelectedIndex], "loader") : "";

    private void UpdateButtons()
    {
        var has = SelectedId.Length > 0 && !_busy;
        var isPrism = _list.SelectedIndex >= 0 && _list.SelectedIndex < _versions.Count && Store.B(_versions[_list.SelectedIndex], "prism");
        _setCurrent.IsEnabled = has;
        _verify.IsEnabled = has && !isPrism;
        _delete.IsEnabled = has && !isPrism;
        _addLoader.IsEnabled = has && !isPrism && SelectedLoader.Length == 0;
    }

    private void Reload()
    {
        _versions = Store.Versions.OfType<JsonObject>().ToList();
        var rows = _versions.Select(v =>
        {
            var cur = Store.B(v, "current") ? "  ·  当前" : "";
            if (Store.B(v, "prism"))
            {
                var loader = Store.S(v, "loader");
                var tag = loader.Length > 0 ? $"{loader} {Store.S(v, "loaderVersion")}" : "原版";
                return $"{Store.S(v, "name")}  [Prism · {tag}]  ·  Java {Store.N(v, "javaMajor"):0}{cur}";
            }
            return $"{Store.S(v, "id")}{(Store.S(v, "loader").Length > 0 ? "" : "  (原版)")}  ·  Java {Store.N(v, "javaMajor"):0}  ·  {Look.HumanSize(Store.N(v, "size"))}{cur}";
        }).ToList();
        var sel = _versions.FindIndex(v => Store.B(v, "current"));
        _list.SetItems(rows, sel);
        var prismCount = _versions.Count(v => Store.B(v, "prism"));
        _summary.Text = $"{_versions.Count} 个本地版本（含 Prism {prismCount} 个） · 目录 {Store.S(Store.Layout, "versionsDir")}";
        UpdateButtons();
    }

    private void SetBusy(bool on, string what)
    {
        _busy = on;
        _bar.Value = 0;
        _pct.Text = on ? what : "";
        _progRow.IsVisible = on;
        UpdateButtons();
    }

    private void OnProgress(JsonNode p)
    {
        var done = Store.N(p, "done");
        var total = Store.N(p, "total");
        Dispatcher.UIThread.Post(() =>
        {
            if (total > 0) { _bar.Value = done / total * 100; _pct.Text = $"{Store.S(p, "stage")}  {done:0}/{total:0}"; }
            else _pct.Text = Store.S(p, "stage");
        });
        if (total == 0 || !Store.B(p, "ok", true) || Store.S(p, "stage") is "summary" or "version")
            _log.Append($"[{Store.S(p, "stage")}] {Store.S(p, "label")}  {Store.S(p, "note")}");
    }

    private async Task SetCurrentAsync()
    {
        var id = SelectedId;
        if (id.Length == 0) return;
        try
        {
            var isPrism = _list.SelectedIndex >= 0 && _list.SelectedIndex < _versions.Count && Store.B(_versions[_list.SelectedIndex], "prism");
            var loader = isPrism ? "" : SelectedLoader;
            await Store.SetConfigAsync(new JsonObject
            {
                ["version"] = id,
                ["profile"] = loader,
                ["fabric"] = loader == "fabric",
            });
            _shell.SetStatus($"当前版本 → {id}", App.Accent);
        }
        catch (Exception ex) { _shell.Fail("切换版本", ex); }
    }

    private async Task RunOnSelected(string mode)
    {
        var id = SelectedId;
        var baseV = SelectedBase;
        if (id.Length == 0 || _busy) return;
        SetBusy(true, mode == "verify" ? "校验中" : "安装加载器");
        _log.Clear();
        _cts = new CancellationTokenSource();
        try
        {
            var args = new List<string> { "install", baseV };
            var loader = mode == "loader"
                ? (_loader.SelectedIndex switch { 1 => "quilt", 2 => "neoforge", _ => "fabric" })
                : SelectedLoader;
            if (loader.Length > 0)
            {
                args.Add("--loader");
                args.Add(loader);
                var lv = _loaderVer.SelectedItem?.ToString()?.Split(' ')[0] ?? "";
                if (mode == "verify")
                {
                    var lr = await Core.RunAsync(null, _cts.Token, "loader-versions", loader);
                    lv = Store.S(lr, "installed");
                }
                if (lv.Length > 0) { args.Add("--loader-version"); args.Add(lv); }
            }
            if (mode == "verify") args.Add("--verify");
            _log.Append(mode == "verify" ? $"校验 {id}（缺失 / 损坏的文件会补下）" : $"给 {baseV} 安装 {loader}");
            var r = await Core.RunAsync(OnProgress, _cts.Token, args.ToArray());
            if (!Core.Ok(r)) throw new CoreException(Core.Error(r));
            _bar.Value = 100;
            _pct.Text = "完成";
            _log.Append($"完成：检查 {Store.N(r, "checked"):0} · 新下载 {Store.N(r, "downloaded"):0} · 失败 {Store.N(r, "failed"):0}");
            _shell.SetStatus($"{id} 处理完成", App.Accent);
            await Store.RefreshAsync();
        }
        catch (OperationCanceledException) { _log.Append("已取消"); _shell.SetStatus("已取消", App.Amber); }
        catch (Exception ex) { _log.Append(ex.Message); _shell.Fail("版本操作", ex); }
        finally { SetBusy(false, ""); }
    }

    private async Task LoadLoaderVersionsAsync()
    {
        var loader = _loader.SelectedIndex switch { 1 => "quilt", 2 => "neoforge", _ => "fabric" };
        _loaderVer.IsEnabled = false;
        try
        {
            var r = await Core.RunAsync(null, CancellationToken.None, "loader-versions", loader);
            if (!Core.Ok(r)) throw new CoreException(Core.Error(r));
            var list = (r["versions"] as JsonArray ?? []).OfType<JsonObject>().ToList();
            var items = list.Select(v => Store.S(v, "version") + (Store.B(v, "stable") ? "  (stable)" : "")).ToList();
            var pick = Math.Max(list.FindIndex(v => Store.B(v, "stable")), 0);
            Dispatcher.UIThread.Post(() =>
            {
                _loaderVer.ItemsSource = items;
                _loaderVer.SelectedIndex = pick;
                _loaderVer.IsEnabled = true;
            });
        }
        catch (Exception ex) { _shell.Fail("获取加载器版本", ex); }
    }

    private async Task DeleteAsync()
    {
        var id = SelectedId;
        if (id.Length == 0 || _busy) return;
        SetBusy(true, "删除");
        try
        {
            var r = await Core.RunAsync(null, CancellationToken.None, "delete-version", id);
            if (!Core.Ok(r)) throw new CoreException(Core.Error(r));
            _log.Append($"{id} 已移到回收站（{Store.S(Store.Layout, "trashDir")}）");
            _shell.SetStatus($"{id} 已移到回收站", App.Accent);
            await Store.RefreshAsync();
        }
        catch (Exception ex) { _shell.Fail("删除版本", ex); }
        finally { SetBusy(false, ""); }
    }
}
