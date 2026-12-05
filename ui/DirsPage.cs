using Avalonia;
using Avalonia.Controls;
using Avalonia.Media;
using Avalonia.Platform.Storage;
using Avalonia.Threading;
using System.Diagnostics;
using System.Text.Json.Nodes;

namespace Mc263.Launcher;

/// <summary>游戏目录页：换目录 / 打开目录 / 看各候选目录的体量。</summary>
public sealed class DirsPage : UserControl, IRefreshable
{
    private readonly MainWindow _shell;
    private readonly TextBox _path = Look.Box("", "游戏目录（留空 = <数据根>/minecraft）", null, 520);
    private readonly PickList _list = new();
    private readonly TextBlock _info = Look.Text("", 12, App.Ink2, mono: true);
    private bool _loading;

    public DirsPage(MainWindow shell)
    {
        _shell = shell;
        var browse = Look.Btn("浏览…", () => _ = BrowseAsync());
        var apply = Look.Btn("使用这个目录", () => _ = ApplyAsync(), App.Accent);
        var open = Look.Btn("在文件管理器中打开", () => OpenDir(_path.Text ?? ""));
        var openVersions = Look.Btn("打开版本目录", () => OpenDir(Store.S(Store.Layout, "versionsDir")));
        var top = Look.V(8,
            Look.Label("当前游戏目录"),
            Look.H(8, _path, browse, apply, open),
            _info,
            Look.H(8, openVersions));
        var card = Look.Card(top);

        var root = new Grid { RowDefinitions = new RowDefinitions("Auto,12,*") };
        root.Children.Add(card);
        var listCard = Look.Card(new Grid { Children = { _list } });
        Grid.SetRow(listCard, 2);
        root.Children.Add(listCard);
        Content = root;
        Store.Changed += Reload;
        Reload();
    }

    public void Refresh() => _ = LoadListAsync();

    private void Reload()
    {
        if (_loading) return;
        _loading = true;
        _path.Text = Store.S(Store.Layout, "gameDir");
        _loading = false;
        _info.Text = $"数据根 {Store.S(Store.Layout, "root")} · 配置 {Store.S(Store.Layout, "configFile")} · 可用磁盘 {Store.N(Store.State, "diskMb"):0} MB";
    }

    private async Task LoadListAsync()
    {
        try
        {
            var r = await Core.RunAsync(null, CancellationToken.None, "dirs");
            if (!Core.Ok(r)) throw new CoreException(Core.Error(r));
            var rows = (r["dirs"] as JsonArray ?? []).OfType<JsonObject>().Select(d =>
                $"{Store.S(d, "path")}  ·  版本 {Store.N(d, "versions"):0} · mods {Store.N(d, "mods"):0} · {Look.HumanSize(Store.N(d, "size"))}{(Store.B(d, "current") ? "  ·  当前" : "")}").ToList();
            Dispatcher.UIThread.Post(() => _list.SetItems(rows));
        }
        catch (Exception ex) { _shell.Fail("扫描目录", ex); }
    }

    private async Task BrowseAsync()
    {
        try
        {
            var top = TopLevel.GetTopLevel(this);
            if (top is null) return;
            var folders = await top.StorageProvider.OpenFolderPickerAsync(new FolderPickerOpenOptions
            {
                Title = "选择游戏目录",
                AllowMultiple = false,
            });
            if (folders.Count > 0 && folders[0].Path.IsFile)
                _path.Text = folders[0].Path.LocalPath;
        }
        catch (Exception ex) { _shell.Fail("选择目录", ex); }
    }

    private async Task ApplyAsync()
    {
        var p = (_path.Text ?? "").Trim();
        try
        {
            await Store.SetConfigAsync(new JsonObject { ["gameDir"] = p.Length == 0 ? null : p });
            _shell.SetStatus(p.Length == 0 ? "已改回默认目录" : $"游戏目录 → {p}", App.Accent);
            await Store.RefreshAsync();
            await LoadListAsync();
        }
        catch (Exception ex) { _shell.Fail("切换目录", ex); }
    }

    internal static void OpenDir(string path)
    {
        if (string.IsNullOrEmpty(path) || !Directory.Exists(path)) return;
        try { Process.Start(new ProcessStartInfo("xdg-open", path) { UseShellExecute = false }); }
        catch { /* 没有 xdg-open 就算了 */ }
    }
}
