using Avalonia;
using Avalonia.Controls;
using Avalonia.Media;
using Avalonia.Threading;
using System.Text.Json.Nodes;

namespace Mc263.Launcher;

/// <summary>资源下载页：Modrinth 搜索 Mod / 资源包 / 光影，选版本后安装（required 前置自动带上）。</summary>
public sealed class ModrinthPage : UserControl, IRefreshable
{
    private static readonly string[] Types = ["mod", "resourcepack", "shader"];
    private static readonly string[] TypeNames = ["Mod", "资源包", "光影"];
    private static readonly string[] Sorts = ["relevance", "downloads", "newest", "updated"];
    private static readonly string[] SortNames = ["相关度", "下载量", "最新", "最近更新"];

    private readonly MainWindow _shell;
    private readonly ComboBox _type = Look.Select(TypeNames, 0, null, 110);
    private readonly TextBox _query = Look.Box("", "搜 Modrinth（例如 sodium）", null, 260);
    private readonly ComboBox _sort = Look.Select(SortNames, 0, null, 130);
    private readonly Button _search = Look.Btn("搜索", () => { });
    private readonly PickList _hits = new();
    private readonly ComboBox _versions = Look.Select([], 0, null, 320);
    private readonly Button _install = Look.Btn("安装到当前版本", () => { }, App.Accent);
    private readonly Button _cancel = Look.Btn("取消", () => { }, App.Red);
    private readonly ProgressBar _bar = Look.Progress();
    private readonly TextBlock _pct = Look.Text("", 12, App.Ink2, mono: true);
    private readonly Grid _progRow;
    private readonly LogView _log = new("Modrinth");
    private readonly TextBlock _hint = Look.Text("", 12, App.Ink2);
    private List<(string Id, string Title)> _hitIds = [];
    private List<string> _versionIds = [];
    private CancellationTokenSource? _cts;
    private bool _busy;

    public ModrinthPage(MainWindow shell)
    {
        _shell = shell;
        _progRow = Look.ProgressRow(_bar, _pct);
        _progRow.IsVisible = false;
        _install.IsEnabled = false;
        _cancel.IsEnabled = false;
        _versions.IsEnabled = false;
        Build();
        _search.Click += (_, _) => _ = SearchAsync();
        _install.Click += (_, _) => _ = InstallAsync();
        _cancel.Click += (_, _) => _cts?.Cancel();
        _type.SelectionChanged += (_, _) => { _hits.SetItems([]); _hitIds = []; _versions.ItemsSource = null; _versions.IsEnabled = false; _install.IsEnabled = false; };
        _hits.Selected += idx => { _ = LoadVersionsAsync(); };
    }

    private void Build()
    {
        var top = Look.H(10, _type, _query, _sort, _search);
        var right = new Grid { RowDefinitions = new RowDefinitions("Auto,Auto,Auto,12,*") };
        var ver = Look.V(6, Look.Label("版本"), _versions, Look.H(10, _install, _cancel));
        right.Children.Add(ver);
        Grid.SetRow(_hint, 1);
        right.Children.Add(_hint);
        Grid.SetRow(_progRow, 2);
        right.Children.Add(_progRow);
        Grid.SetRow(_log, 4);
        right.Children.Add(_log);

        var grid = new Grid { ColumnDefinitions = new ColumnDefinitions("*,440"), ColumnSpacing = 16 };
        grid.Children.Add(_hits);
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
        _hint.Text = $"装到当前版本 {Store.CurrentVersionId} 的目录";
    }

    private string Type => Types[Math.Max(_type.SelectedIndex, 0)];
    private string Sort => Sorts[Math.Max(_sort.SelectedIndex, 0)];

    private async Task SearchAsync()
    {
        var q = (_query.Text ?? "").Trim();
        if (q.Length == 0 || _busy) return;
        _search.IsEnabled = false;
        _shell.SetStatus("正在搜索 Modrinth…");
        try
        {
            var r = await Core.RunAsync(null, CancellationToken.None, "mods", "search", "--q", q, "--type", Type, "--sort", Sort);
            if (!Core.Ok(r)) throw new CoreException(Core.Error(r));
            var hits = (r["hits"] as JsonArray ?? []).OfType<JsonObject>().ToList();
            _hitIds = hits.Select(h => (Store.S(h, "id"), Store.S(h, "title"))).ToList();
            var rows = hits.Select(h => $"{Store.S(h, "title")}  —  {Store.S(h, "author")}  ·  {Store.N(h, "downloads"):0} 次下载").ToList();
            Dispatcher.UIThread.Post(() => _hits.SetItems(rows, hits.Count > 0 ? 0 : -1));
            _shell.SetStatus($"{hits.Count} 个结果（{Store.S(r, "game")} / {Store.S(r, "loader")}）");
            if (hits.Count > 0) await LoadVersionsAsync();
        }
        catch (Exception ex)
        {
            _shell.Fail("搜索", ex);
        }
        finally
        {
            _search.IsEnabled = true;
        }
    }

    private async Task LoadVersionsAsync()
    {
        var idx = _hits.SelectedIndex;
        if (idx < 0 || idx >= _hitIds.Count) return;
        _install.IsEnabled = false;
        _versions.IsEnabled = false;
        _versions.ItemsSource = new List<string> { "（读取中…）" };
        _versions.SelectedIndex = 0;
        try
        {
            var r = await Core.RunAsync(null, CancellationToken.None, "mods", "versions", _hitIds[idx].Id, "--type", Type);
            if (!Core.Ok(r)) throw new CoreException(Core.Error(r));
            var list = (r["versions"] as JsonArray ?? []).OfType<JsonObject>().ToList();
            _versionIds = list.Select(v => Store.S(v, "id")).ToList();
            var items = list.Select(v =>
                $"{Store.S(v, "name")}  ·  {Store.S(v, "versionType")}  ·  {Store.S(v["file"] as JsonObject, "filename")}").ToList();
            Dispatcher.UIThread.Post(() =>
            {
                _versions.ItemsSource = items;
                _versions.SelectedIndex = items.Count > 0 ? 0 : -1;
                _versions.IsEnabled = items.Count > 0;
                _install.IsEnabled = items.Count > 0 && !_busy;
            });
        }
        catch (Exception ex)
        {
            Dispatcher.UIThread.Post(() => _versions.ItemsSource = null);
            _shell.Fail("获取版本", ex);
        }
    }

    private async Task InstallAsync()
    {
        var idx = _hits.SelectedIndex;
        var vi = _versions.SelectedIndex;
        if (_busy || idx < 0 || idx >= _hitIds.Count || vi < 0 || vi >= _versionIds.Count) return;
        _busy = true;
        _install.IsEnabled = false;
        _cancel.IsEnabled = true;
        _progRow.IsVisible = true;
        _bar.Value = 0;
        _log.Clear();
        _shell.SetStatus($"正在安装 {_hitIds[idx].Title} …", App.Blue);
        _cts = new CancellationTokenSource();
        try
        {
            void OnEvent(JsonNode e)
            {
                if (Store.S(e, "event") == "plan")
                {
                    foreach (var n in (e["resolved"] as JsonArray ?? []).OfType<JsonObject>())
                        _log.Append($"将下载：{Store.S(n, "title")} → {Store.S(n, "file")}{(Store.B(n, "cached") ? "（已有）" : "")}");
                    foreach (var n in (e["manual"] as JsonArray ?? []).OfType<JsonObject>())
                        _log.Append($"需要手动下载：{Store.S(n, "title")} · {Store.S(n, "reason")}\n    {Store.S(n, "url")}");
                }
                else
                {
                    var done = Store.N(e, "done");
                    var total = Store.N(e, "total");
                    Dispatcher.UIThread.Post(() =>
                    {
                        if (total > 0) { _bar.Value = done / total * 100; _pct.Text = $"{done:0}/{total:0}"; }
                    });
                    if (!Store.B(e, "ok", true)) _log.Append($"失败：{Store.S(e, "label")} · {Store.S(e, "note")}");
                }
            }
            var args = new List<string> { "mods", "install", _hitIds[idx].Id, "--type", Type, "--version-id", _versionIds[vi] };
            var r = await Core.RunAsync(OnEvent, _cts.Token, args.ToArray());
            var manual = (r["manual"] as JsonArray ?? []).Count;
            if (!Core.Ok(r))
            {
                foreach (var f in (r["failures"] as JsonArray ?? [])) _log.Append("失败：" + (f?.ToString() ?? ""));
                throw new CoreException(Core.Error(r));
            }
            _bar.Value = 100;
            _pct.Text = "完成";
            _log.Append($"完成：新装 {(r["installed"] as JsonArray)?.Count ?? 0} 个，已有 {(r["cached"] as JsonArray)?.Count ?? 0} 个" +
                        (manual > 0 ? $"，还有 {manual} 个前置要手动下载" : ""));
            _shell.SetStatus($"{_hitIds[idx].Title} 已安装" + (manual > 0 ? $"（{manual} 个前置需手动下载，见日志）" : ""), manual > 0 ? App.Amber : App.Accent);
            await Store.RefreshAsync();
        }
        catch (OperationCanceledException)
        {
            _log.Append("已取消");
            _shell.SetStatus("安装已取消", App.Amber);
        }
        catch (Exception ex)
        {
            _log.Append(ex.Message);
            _shell.Fail("安装", ex);
        }
        finally
        {
            _busy = false;
            _cancel.IsEnabled = false;
            _install.IsEnabled = _versions.IsEnabled;
        }
    }
}
