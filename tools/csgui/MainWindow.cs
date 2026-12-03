using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.Shapes;
using Avalonia.Layout;
using Avalonia.Media;

namespace Mc263.Shot;

/// <summary>
/// 主窗口：照 mc263 的七页布局画一张草图（启动游戏页）。
/// 纯代码搭界面，不用 XAML —— 这个项目就是拿来出图的，少一层文件更好改。
/// </summary>
public sealed class MainWindow : Window
{
    private static readonly string[] Pages =
        { "启动游戏", "下载游戏", "资源下载", "版本管理", "游戏目录", "资源", "支持" };

    public MainWindow()
    {
        Title = "mc263 · C# 界面草图";
        Width = 980;
        Height = 680;
        Background = new SolidColorBrush(App.Paper);
        FontFamily = Look.Sans;

        var root = new Grid
        {
            RowDefinitions = new RowDefinitions("56,*,30"),
            Background = new SolidColorBrush(App.Paper),
        };

        root.Children.Add(Header());
        var body = Body();
        Grid.SetRow(body, 1);
        root.Children.Add(body);
        var foot = Footer();
        Grid.SetRow(foot, 2);
        root.Children.Add(foot);

        Content = root;
    }

    // ---------------- 顶部：品牌 + 七个标签 + 版本 ----------------
    private static Control Header()
    {
        var bar = new Grid
        {
            ColumnDefinitions = new ColumnDefinitions("Auto,*,Auto"),
            Background = new SolidColorBrush(App.Paper),
        };

        var left = new StackPanel
        {
            Orientation = Orientation.Horizontal,
            Spacing = 10,
            VerticalAlignment = VerticalAlignment.Center,
            Margin = new Thickness(20, 0, 24, 0),
            Children = { Logo(24), Look.Text("mc263", 16, bold: true) },
        };
        bar.Children.Add(left);

        var tabs = new StackPanel
        {
            Orientation = Orientation.Horizontal,
            Spacing = 2,
            VerticalAlignment = VerticalAlignment.Center,
        };
        for (var i = 0; i < Pages.Length; i++)
            tabs.Children.Add(Tab(Pages[i], i == 0));
        Grid.SetColumn(tabs, 1);
        bar.Children.Add(tabs);

        var right = new StackPanel
        {
            Orientation = Orientation.Horizontal,
            Spacing = 10,
            VerticalAlignment = VerticalAlignment.Center,
            Margin = new Thickness(0, 0, 20, 0),
            Children =
            {
                Border(new TextBlock
                {
                    Text = "26.3",
                    FontFamily = Look.Mono,
                    FontSize = 12,
                    Foreground = new SolidColorBrush(App.Green),
                }, App.GreenSoft, 8),
                Look.Text("设置", 12, App.Ink2),
            },
        };
        Grid.SetColumn(right, 2);
        bar.Children.Add(right);

        return new Border
        {
            Child = bar,
            BorderBrush = new SolidColorBrush(App.Line),
            BorderThickness = new Thickness(0, 0, 0, 1),
        };
    }

    private static Control Tab(string text, bool active)
    {
        var label = Look.Text(text, 13, active ? App.Green : App.Ink2, bold: active);
        return new Border
        {
            Child = label,
            Padding = new Thickness(12, 17, 12, 15),
            BorderBrush = new SolidColorBrush(active ? App.Green : Colors.Transparent),
            BorderThickness = new Thickness(0, 0, 0, 2),
        };
    }

    // ---------------- 主体：左边配置卡，右边日志 ----------------
    private static Control Body()
    {
        var grid = new Grid
        {
            ColumnDefinitions = new ColumnDefinitions("*,360"),
            Margin = new Thickness(20),
            ColumnSpacing = 16,
        };

        var left = new StackPanel { Spacing = 12 };
        left.Children.Add(VersionRow());
        left.Children.Add(JavaRow());
        left.Children.Add(MemoryRow());
        left.Children.Add(DisplayRow());
        left.Children.Add(LaunchButton());
        grid.Children.Add(left);

        var log = LogPanel();
        Grid.SetColumn(log, 1);
        grid.Children.Add(log);

        return grid;
    }

    private static Control VersionRow() => Look.Card(new StackPanel
    {
        Spacing = 6,
        Children =
        {
            Look.Label("版本"),
            new StackPanel
            {
                Orientation = Orientation.Horizontal,
                Spacing = 10,
                Children =
                {
                    Look.Text("26.3", 20, bold: true),
                    Badge("原版"),
                    Look.Text("versions/26.3/", 12, App.Ink3, mono: true),
                },
            },
        },
    });

    private static Control JavaRow() => Look.Card(new StackPanel
    {
        Spacing = 6,
        Children =
        {
            Look.Label("Java"),
            new StackPanel
            {
                Orientation = Orientation.Horizontal,
                Spacing = 10,
                Children =
                {
                    Look.Text("25.0.1", 16, bold: true),
                    Look.Text("探测到 2 个运行时 · 达标", 12, App.Ink2),
                    Badge("自动"),
                },
            },
        },
    });

    private static Control MemoryRow()
    {
        var canvas = new Canvas { Height = 10, Margin = new Thickness(0, 2, 0, 0) };
        var track = new Rectangle
        {
            Height = 10, RadiusX = 5, RadiusY = 5,
            Fill = new SolidColorBrush(App.Paper2),
        };
        var fill = new Rectangle
        {
            Height = 10, Width = 168, RadiusX = 5, RadiusY = 5,
            Fill = new SolidColorBrush(App.Green),
        };
        canvas.Children.Add(track);
        canvas.Children.Add(fill);

        return Look.Card(new StackPanel
        {
            Spacing = 4,
            Children =
            {
                Look.Label("内存"),
                new StackPanel
                {
                    Orientation = Orientation.Horizontal,
                    Spacing = 8,
                    Children = { Look.Text("4096", 16, bold: true), Look.Text("MB · 堆上限", 12, App.Ink2) },
                },
                canvas,
            },
        });
    }

    private static Control DisplayRow() => Look.Card(new StackPanel
    {
        Spacing = 6,
        Children =
        {
            Look.Label("显示方式"),
            new StackPanel
            {
                Orientation = Orientation.Horizontal,
                Spacing = 10,
                Children = { Look.Text("Wayland 原生", 15, bold: true), Badge("XWayland 可回退") },
            },
        },
    });

    private static Control LaunchButton()
    {
        var btn = new Border
        {
            Background = new SolidColorBrush(App.Green),
            CornerRadius = new CornerRadius(10),
            Padding = new Thickness(0, 14),
            Margin = new Thickness(0, 4, 0, 0),
            Child = new TextBlock
            {
                Text = "启动游戏",
                FontSize = 16,
                FontWeight = FontWeight.SemiBold,
                FontFamily = Look.Sans,
                Foreground = Brushes.White,
                HorizontalAlignment = HorizontalAlignment.Center,
            },
        };
        return btn;
    }

    private static Control LogPanel()
    {
        var lines = new (string Time, string Text, Color Color)[]
        {
            ("21:04:11", "扫描 Java：找到 2 个（25.0.1 / 21.0.5）", Color.Parse("#7ee2a8")),
            ("21:04:12", "版本 26.3 · 隔离目录已就绪", Color.Parse("#d8d5ca")),
            ("21:04:12", "校验 jar / libraries / assets … 0 个待补", Color.Parse("#d8d5ca")),
            ("21:04:13", "下载源 bmclapi · 并发 8", Color.Parse("#8b949e")),
            ("21:04:13", "准备启动：--gameDir versions/26.3", Color.Parse("#f3db6d")),
        };

        var stack = new StackPanel { Spacing = 6 };
        stack.Children.Add(new StackPanel
        {
            Orientation = Orientation.Horizontal,
            Spacing = 6,
            Margin = new Thickness(0, 0, 0, 6),
            Children =
            {
                Dot(Color.Parse("#e5484d")), Dot(Color.Parse("#f5a524")), Dot(Color.Parse("#30a46c")),
                Look.Text("  日志 · mc263", 11, Color.Parse("#8b949e"), mono: true),
            },
        });
        foreach (var (t, text, c) in lines)
            stack.Children.Add(new StackPanel
            {
                Orientation = Orientation.Horizontal,
                Spacing = 8,
                Children =
                {
                    Look.Text(t, 11, Color.Parse("#6f7a63"), mono: true),
                    Look.Text(text, 11, c, mono: true),
                },
            });

        return new Border
        {
            Background = new SolidColorBrush(App.TermBg),
            CornerRadius = new CornerRadius(10),
            Padding = new Thickness(14),
            Child = stack,
        };
    }

    private static Control Footer()
    {
        var row = new Grid { ColumnDefinitions = new ColumnDefinitions("*,Auto") };
        row.Children.Add(new TextBlock
        {
            Text = "~/.local/share/mc263 · 沙箱根 mc26-one",
            FontFamily = Look.Mono,
            FontSize = 11,
            Foreground = new SolidColorBrush(App.Ink3),
            VerticalAlignment = VerticalAlignment.Center,
            Margin = new Thickness(20, 0, 0, 0),
        });
        var right = Look.Text("就绪", 11, App.Green, mono: true);
        right.VerticalAlignment = VerticalAlignment.Center;
        right.Margin = new Thickness(0, 0, 20, 0);
        Grid.SetColumn(right, 1);
        row.Children.Add(right);
        return new Border
        {
            Child = row,
            BorderBrush = new SolidColorBrush(App.Line),
            BorderThickness = new Thickness(0, 1, 0, 0),
        };
    }

    // ---------------- 小零件 ----------------
    private static Control Badge(string text) => Border(new TextBlock
    {
        Text = text,
        FontSize = 10.5,
        FontFamily = Look.Sans,
        Foreground = new SolidColorBrush(App.Ink2),
    }, App.Paper2, 6);

    private static Border Border(Control child, Color back, double padX) => new()
    {
        Background = new SolidColorBrush(back),
        CornerRadius = new CornerRadius(999),
        Padding = new Thickness(padX, 2, padX, 2),
        VerticalAlignment = VerticalAlignment.Center,
        Child = child,
    };

    private static Control Dot(Color color) => new Ellipse
    {
        Width = 8, Height = 8,
        Fill = new SolidColorBrush(color),
        VerticalAlignment = VerticalAlignment.Center,
    };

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
