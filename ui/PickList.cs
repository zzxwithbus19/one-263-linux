using Avalonia;
using Avalonia.Controls;
using Avalonia.Media;

namespace Mc263.Launcher;

/// <summary>可选中的单列列表：一行一个 Border，点击高亮。</summary>
public sealed class PickList : Border
{
    private readonly StackPanel _rows = new() { Spacing = 2 };
    private readonly List<Border> _items = [];
    private readonly List<string> _texts = [];
    private readonly Color _soft;
    private readonly Color _tone;

    public PickList(Color? tone = null, Color? toneSoft = null)
    {
        _tone = tone ?? App.Accent;
        _soft = toneSoft ?? App.AccentSoft;
        Background = new SolidColorBrush(App.Paper2);
        BorderBrush = new SolidColorBrush(App.Line);
        BorderThickness = new Thickness(1);
        CornerRadius = new CornerRadius(8);
        MinHeight = 200;
        Padding = new Thickness(6);
        Child = new ScrollViewer
        {
            Content = _rows,
            HorizontalScrollBarVisibility = Avalonia.Controls.Primitives.ScrollBarVisibility.Disabled,
        };
    }

    public event Action<int>? Selected;
    public int SelectedIndex { get; private set; } = -1;
    public string SelectedText => SelectedIndex >= 0 && SelectedIndex < _texts.Count ? _texts[SelectedIndex] : "";

    public void SetItems(IEnumerable<string> items, int select = -1)
    {
        _rows.Children.Clear();
        _items.Clear();
        _texts.Clear();
        var list = items.ToList();
        if (list.Count == 0)
            _rows.Children.Add(new Border
            {
                Child = Look.Text("暂无内容", 12, App.Ink3),
                Padding = new Thickness(10, 8, 10, 8),
            });
        foreach (var t in list)
        {
            var idx = _texts.Count;
            _texts.Add(t);
            var row = new Border
            {
                Child = Look.Text(t, 12.5),
                Padding = new Thickness(10, 6, 10, 6),
                CornerRadius = new CornerRadius(6),
                Background = new SolidColorBrush(Colors.Transparent),
                Cursor = new Avalonia.Input.Cursor(Avalonia.Input.StandardCursorType.Hand),
            };
            row.PointerEntered += (_, _) =>
            {
                if (SelectedIndex != idx) row.Background = new SolidColorBrush(App.Hover);
            };
            row.PointerExited += (_, _) =>
            {
                if (SelectedIndex != idx) row.Background = new SolidColorBrush(Colors.Transparent);
            };
            row.PointerPressed += (_, _) =>
            {
                if (SelectedIndex == idx) return;
                Highlight(idx);
                Selected?.Invoke(idx);
            };
            _items.Add(row);
            _rows.Children.Add(row);
        }
        Highlight(select);
    }

    private void Highlight(int idx)
    {
        SelectedIndex = idx < 0 || idx >= _items.Count ? -1 : idx;
        for (var i = 0; i < _items.Count; i++)
        {
            var on = i == SelectedIndex;
            _items[i].Background = new SolidColorBrush(on ? _soft : Colors.Transparent);
            if (_items[i].Child is TextBlock tb)
                tb.Foreground = new SolidColorBrush(on ? _tone : App.Ink);
        }
    }
}
