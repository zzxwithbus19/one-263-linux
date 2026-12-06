using Avalonia;
using Avalonia.Controls;
using Avalonia.Threading;
using System.Text.Json.Nodes;

namespace Mc263.Launcher;

/// <summary>资源页：当前版本的存档 / 资源包 / 光影 / Mod，启用切换、移到回收站、还原。</summary>
public sealed class ResourcesPage : UserControl, IRefreshable
{
    private static readonly string[] Groups = ["saves", "resourcepacks", "shaderpacks", "mods"];
    private static readonly string[] GroupNames = ["存档", "资源包", "光影", "Mod"];

    private readonly MainWindow _shell;
    private readonly Dictionary<string, List<JsonObject>> _entries = [];
    private readonly Dictionary<string, PickList> _lists = [];
    private readonly PickList _trash = new();
    private readonly TextBlock _trashInfo = Look.Text("", 12, App.Ink2, mono: true);
    private List<string> _trashWhen = [];

    public ResourcesPage(MainWindow shell)
    {
        _shell = shell;
        var tabs = new TabControl();
        var tabItems = new List<TabItem>();
        for (var i = 0; i < Groups.Length; i++)
        {
            var g = Groups[i];
            var list = new PickList();
            _lists[g] = list;
            _entries[g] = [];
            var toggle = Look.Btn("启用 / 禁用", () => _ = ActAsync(g, "toggle"));
            var del = Look.Btn("移到回收站", () => _ = ActAsync(g, "trash"), App.Red);
            var open = Look.Btn("打开目录", () => DirsPage.OpenDir(System.IO.Path.Combine(Store.S(Store.Layout, "isolated"), g)));
            var page = new Grid { RowDefinitions = new RowDefinitions("Auto,8,*") };
            page.Children.Add(Look.H(10, toggle, del, open));
            Grid.SetRow(list, 2);
            page.Children.Add(list);
            tabItems.Add(new TabItem { Header = GroupNames[i], Content = page });
        }

        tabs.ItemsSource = tabItems;
        var restore = Look.Btn("还原", () => _ = TrashActAsync("restore"));
        var empty = Look.Btn("清空回收站", () => _ = TrashActAsync("empty"), App.Red);
        var trashCard = Look.Card(new Grid { RowDefinitions = new RowDefinitions("Auto,8,Auto,8,160"), Children = { } });
        var trashGrid = (Grid)trashCard.Child!;
        var head = Look.H(10, Look.Label("回收站"), _trashInfo, restore, empty);
        trashGrid.Children.Add(head);
        Grid.SetRow(_trash, 4);
        trashGrid.Children.Add(_trash);

        var root = new Grid { RowDefinitions = new RowDefinitions("*,12,Auto") };
        root.Children.Add(tabs);
        Grid.SetRow(trashCard, 2);
        root.Children.Add(trashCard);
        Content = root;
        Store.Changed += Reload;
        Reload();
        _ = LoadTrashAsync();
    }

    public void Refresh()
    {
        Reload();
        _ = LoadTrashAsync();
    }

    private void Reload()
    {
        foreach (var g in Groups)
        {
            var arr = Store.Resources[g] as JsonArray ?? [];
            var list = arr.OfType<JsonObject>().ToList();
            _entries[g] = list;
            var rows = list.Select(e =>
                $"{(Store.B(e, "enabled") ? "● " : "○ ")}{Store.S(e, "name")}  ·  {Look.HumanSize(Store.N(e, "size"))}{(Store.B(e, "isDir") ? "  ·  文件夹" : "")}{(Store.B(e, "enabled") ? "" : "  ·  已禁用")}").ToList();
            _lists[g].SetItems(rows);
        }
        _trashInfo.Text = $"{Store.S(Store.Layout, "trashDir")}";
    }

    private async Task ActAsync(string group, string act)
    {
        var idx = _lists[group].SelectedIndex;
        if (idx < 0 || idx >= _entries[group].Count) return;
        var e = _entries[group][idx];
        var path = Store.S(e, "path");
        try
        {
            var r = act == "trash"
                ? await Core.RunAsync(null, CancellationToken.None, "trash", path)
                : await Core.RunAsync(null, CancellationToken.None, "toggle", path, Store.B(e, "enabled") ? "off" : "on");
            if (!Core.Ok(r)) throw new CoreException(Core.Error(r));
            _shell.SetStatus($"{Store.S(e, "name")} {(act == "trash" ? "已移到回收站" : Store.B(r, "enabled") ? "已启用" : "已禁用")}", App.Accent);
            await Store.RefreshAsync();
            if (act == "trash") await LoadTrashAsync();
        }
        catch (Exception ex) { _shell.Fail("操作", ex); }
    }

    private async Task LoadTrashAsync()
    {
        try
        {
            var r = await Core.RunAsync(null, CancellationToken.None, "trash-list");
            if (!Core.Ok(r)) throw new CoreException(Core.Error(r));
            var items = (r["items"] as JsonArray ?? []).OfType<JsonObject>().ToList();
            _trashWhen = items.Select(t => Store.S(t, "when")).ToList();
            var rows = items.Select(t => $"{Store.S(t, "when")}  ·  {Store.S(t, "name")}  ·  {Look.HumanSize(Store.N(t, "size"))}  ←  {Store.S(t, "original")}").ToList();
            Dispatcher.UIThread.Post(() => _trash.SetItems(rows));
            _trashInfo.Text = $"{Store.S(Store.Layout, "trashDir")} · 共 {Look.HumanSize(Store.N(r, "total"))}";
        }
        catch (Exception ex) { _shell.Fail("读取回收站", ex); }
    }

    private async Task TrashActAsync(string act)
    {
        try
        {
            if (act == "restore")
            {
                var idx = _trash.SelectedIndex;
                if (idx < 0 || idx >= _trashWhen.Count) return;
                var r = await Core.RunAsync(null, CancellationToken.None, "restore", _trashWhen[idx]);
                if (!Core.Ok(r)) throw new CoreException(Core.Error(r));
                _shell.SetStatus($"已还原 {Store.S(r, "restored")}", App.Accent);
            }
            else
            {
                var r = await Core.RunAsync(null, CancellationToken.None, "empty-trash");
                if (!Core.Ok(r)) throw new CoreException(Core.Error(r));
                _shell.SetStatus($"回收站已清空，释放 {Look.HumanSize(Store.N(r, "freed"))}", App.Accent);
            }
            await Store.RefreshAsync();
            await LoadTrashAsync();
        }
        catch (Exception ex) { _shell.Fail("回收站", ex); }
    }
}
