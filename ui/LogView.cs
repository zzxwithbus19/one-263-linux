using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.Primitives;
using Avalonia.Layout;
using Avalonia.Media;
using Avalonia.Threading;

namespace Mc263.Launcher;

/// <summary>深色日志面板：Append 线程安全，自动截到最近 600 行，自动滚到底。</summary>
public sealed class LogView : Border
{
    private readonly TextBlock _text = new()
    {
        FontFamily = Look.Mono,
        FontSize = 11.5,
        Foreground = new SolidColorBrush(App.TermFg),
        TextWrapping = TextWrapping.NoWrap,
    };
    private readonly ScrollViewer _scroll;
    private readonly TextBlock _hint = new()
    {
        Text = "还没有日志\n点「启动游戏」后，游戏输出会实时打在这里",
        FontFamily = Look.Mono,
        FontSize = 11.5,
        LineHeight = 20,
        Foreground = new SolidColorBrush(App.Ink3),
        TextWrapping = TextWrapping.Wrap,
    };
    private readonly List<string> _lines = [];
    private readonly object _gate = new();

    public LogView(string title = "日志")
    {
        _scroll = new ScrollViewer
        {
            Content = _text,
            HorizontalScrollBarVisibility = ScrollBarVisibility.Auto,
            VerticalScrollBarVisibility = ScrollBarVisibility.Auto,
        };
        var head = Look.H(6, Dot(Color.Parse("#e5484d")), Dot(Color.Parse("#f5a524")), Dot(Color.Parse("#30a46c")),
            Look.Text("  " + title, 11, App.Ink3, mono: true));
        head.Margin = new Thickness(0, 0, 0, 6);
        var panel = new Grid { RowDefinitions = new RowDefinitions("Auto,*") };
        panel.Children.Add(head);
        Grid.SetRow(_scroll, 1);
        panel.Children.Add(_scroll);
        Grid.SetRow(_hint, 1);
        panel.Children.Add(_hint);
        Background = new SolidColorBrush(App.TermBg);
        BorderBrush = new SolidColorBrush(App.Line);
        BorderThickness = new Thickness(1);
        CornerRadius = new CornerRadius(12);
        Padding = new Thickness(12);
        // 不裁的话长行会画到面板外面去（NoWrap 的 TextBlock 不自动裁剪）
        ClipToBounds = true;
        Child = panel;
    }

    public void Clear()
    {
        lock (_gate) _lines.Clear();
        Dispatcher.UIThread.Post(() =>
        {
            _text.Text = "";
            _hint.IsVisible = true;
        });
    }

    public void Append(string line)
    {
        string snapshot;
        lock (_gate)
        {
            foreach (var l in line.Split('\n'))
                _lines.Add(l);
            if (_lines.Count > 600) _lines.RemoveRange(0, _lines.Count - 600);
            snapshot = string.Join('\n', _lines);
        }
        Dispatcher.UIThread.Post(() =>
        {
            _text.Text = snapshot;
            _hint.IsVisible = false;
            _scroll.ScrollToEnd();
        });
    }

    private static Control Dot(Color color) => new Avalonia.Controls.Shapes.Ellipse
    {
        Width = 8, Height = 8,
        Fill = new SolidColorBrush(color),
        VerticalAlignment = VerticalAlignment.Center,
    };
}
