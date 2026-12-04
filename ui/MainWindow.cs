using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.Shapes;
using Avalonia.Layout;
using Avalonia.Media;
using System.Text.Json.Nodes;

namespace Mc263.Launcher;

/// <summary>主窗口：顶栏七个页面 + 内容区 + 底栏状态。页面按需创建并缓存。</summary>
public sealed class MainWindow : Window
{
    public static readonly string[] Pages = ["启动游戏", "下载游戏", "资源下载", "版本管理", "游戏目录", "资源", "支持"];

    private readonly ContentControl _host = new();
    private readonly TextBlock _status = Look.Text("就绪", 11, App.Ink3, mono: true);
    private readonly Border[] _tabs;
    private readonly UserControl?[] _cache = new UserControl?[Pages.Length];
    private int _current = -1;

    public MainWindow()
    {
        Title = "mc263";
        Width = 1120;
        Height = 740;
        MinWidth = 980;
        MinHeight = 640;
        WindowStartupLocation = WindowStartupLocation.CenterScreen;
        Background = new SolidColorBrush(App.Paper);
        FontFamily = Look.Sans;

        var root = new Grid
        {
            RowDefinitions = new RowDefinitions("56,*,30"),
            Background = new SolidColorBrush(App.Paper),
        };

        // ---- 顶栏 ----
        var bar = new Grid { ColumnDefinitions = new ColumnDefinitions("Auto,*,Auto") };
        var left = Look.H(10, Logo(24), Look.Text("mc263", 16, bold: true));
        left.Margin = new Thickness(20, 0, 24, 0);
        left.VerticalAlignment = VerticalAlignment.Center;
        bar.Children.Add(left);

        var tabs = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 2, VerticalAlignment = VerticalAlignment.Center };
        _tabs = new Border[Pages.Length];
        for (var i = 0; i < Pages.Length; i++)
        {
            var idx = i;
            _tabs[i] = new Border
            {
                Child = Look.Text(Pages[i], 13, App.Ink2),
                Padding = new Thickness(12, 17, 12, 15),
                BorderBrush = new SolidColorBrush(Colors.Transparent),
                BorderThickness = new Thickness(0, 0, 0, 2),
                Cursor = new Avalonia.Input.Cursor(Avalonia.Input.StandardCursorType.Hand),
            };
            _tabs[i].PointerPressed += (_, _) => Select(idx);
            tabs.Children.Add(_tabs[i]);
        }
        Grid.SetColumn(tabs, 1);
        bar.Children.Add(tabs);

        var right = Look.H(10,
            new Border
            {
                Child = Look.Text("26.3", 12, App.Green, mono: true),
                Background = new SolidColorBrush(App.GreenSoft),
                CornerRadius = new CornerRadius(8),
                Padding = new Thickness(8, 3, 8, 3),
                VerticalAlignment = VerticalAlignment.Center,
            },
            Look.Text("C# · Avalonia", 11, App.Ink3, mono: true));
        right.Margin = new Thickness(0, 0, 20, 0);
        right.VerticalAlignment = VerticalAlignment.Center;
        Grid.SetColumn(right, 2);
        bar.Children.Add(right);

        root.Children.Add(new Border
        {
            Child = bar,
            BorderBrush = new SolidColorBrush(App.Line),
            BorderThickness = new Thickness(0, 0, 0, 1),
        });

        _host.Margin = new Thickness(20);
        Grid.SetRow(_host, 1);
        root.Children.Add(_host);

        // ---- 底栏 ----
        var foot = new Grid { ColumnDefinitions = new ColumnDefinitions("*,Auto,Auto") };
        _status.Margin = new Thickness(20, 0, 0, 0);
        foot.Children.Add(_status);
        var running = Look.Text("● 游戏运行中", 11, App.Green, mono: true);
        running.Margin = new Thickness(0, 0, 20, 0);
        running.IsVisible = false;
        var path = Look.Text("", 11, App.Ink3, mono: true);
        path.Margin = new Thickness(0, 0, 20, 0);
        Grid.SetColumn(running, 1);
        Grid.SetColumn(path, 2);
        foot.Children.Add(running);
        foot.Children.Add(path);
        var footer = new Border
        {
            Child = foot,
            BorderBrush = new SolidColorBrush(App.Line),
            BorderThickness = new Thickness(0, 1, 0, 0),
        };
        Grid.SetRow(footer, 2);
        root.Children.Add(footer);

        Content = root;

        Store.Changed += () =>
        {
            path.Text = Store.S(Store.Layout, "gameDir");
            running.IsVisible = Store.GameRunning;
        };
        Select(0);
    }

    public void SetStatus(string text, Color? tone = null)
    {
        _status.Text = text;
        _status.Foreground = new SolidColorBrush(tone ?? App.Ink3);
    }

    public void Fail(string what, Exception ex)
    {
        SetStatus($"{what}失败：{ex.Message}", App.Red);
    }

    /// <summary>切页（--export --page N 截图用）。</summary>
    public void ShowPage(int i) => Select(i);

    private void Select(int i)
    {
        if (i == _current) return;
        _current = i;
        for (var k = 0; k < _tabs.Length; k++)
        {
            var active = k == i;
            _tabs[k].BorderBrush = new SolidColorBrush(active ? App.Green : Colors.Transparent);
            if (_tabs[k].Child is TextBlock tb)
            {
                tb.Foreground = new SolidColorBrush(active ? App.Green : App.Ink2);
                tb.FontWeight = active ? FontWeight.SemiBold : FontWeight.Normal;
            }
        }
        _cache[i] ??= Pages[i] switch
        {
            "启动游戏" => new LaunchPage(this),
            "下载游戏" => new DownloadPage(this),
            "资源下载" => new ModrinthPage(this),
            "版本管理" => new VersionsPage(this),
            "游戏目录" => new DirsPage(this),
            "资源" => new ResourcesPage(this),
            _ => new SettingsPage(this),
        };
        _host.Content = _cache[i];
        if (_cache[i] is IRefreshable r) r.Refresh();
    }

    protected override void OnOpened(EventArgs e)
    {
        base.OnOpened(e);
        _ = InitAsync();
    }

    private async Task InitAsync()
    {
        SetStatus("正在读取状态…");
        try
        {
            await Store.RefreshAsync();
            var best = Store.Javas.OfType<JsonObject>().Where(j => Store.B(j, "valid")).Select(j => Store.S(j, "version")).FirstOrDefault();
            SetStatus($"就绪 · 版本 {Store.CurrentVersionId}" + (best is null ? "" : $" · Java {best}"));
        }
        catch (Exception ex)
        {
            Fail("读取状态", ex);
        }
    }

    // 四格方块：和网站 / 桌面图标的记号一致，用 Canvas 现画
    private static Control Logo(double size)
    {
        var canvas = new Canvas { Width = size, Height = size };
        canvas.Children.Add(new Rectangle
        {
            Width = size, Height = size, RadiusX = 6, RadiusY = 6,
            Fill = new SolidColorBrush(App.Green),
        });
        var cell = size / 4.6;
        var gap = size / 10;
        for (var r = 0; r < 2; r++)
            for (var c = 0; c < 2; c++)
                canvas.Children.Add(new Rectangle
                {
                    Width = cell, Height = cell, RadiusX = 1.2, RadiusY = 1.2,
                    Fill = new SolidColorBrush(App.Paper),
                    Margin = new Thickness(gap + c * (cell + gap / 2), gap + r * (cell + gap / 2), 0, 0),
                });
        return canvas;
    }
}

/// <summary>切到某页时刷一次数据。</summary>
public interface IRefreshable
{
    void Refresh();
}
