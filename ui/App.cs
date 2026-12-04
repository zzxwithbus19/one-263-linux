using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.ApplicationLifetimes;
using Avalonia.Layout;
using Avalonia.Media;
using Avalonia.Styling;
using Avalonia.Themes.Fluent;

namespace Mc263.Launcher;

public sealed class App : Application
{
    public static readonly Color Ink = Color.Parse("#15191e");
    public static readonly Color Ink2 = Color.Parse("#4a5158");
    public static readonly Color Ink3 = Color.Parse("#7b838b");
    public static readonly Color Line = Color.Parse("#e6e8eb");
    public static readonly Color Green = Color.Parse("#2f8f46");
    public static readonly Color GreenSoft = Color.Parse("#e6f3e9");
    public static readonly Color Red = Color.Parse("#c23a3a");
    public static readonly Color RedSoft = Color.Parse("#fbeaea");
    public static readonly Color Amber = Color.Parse("#9a6b00");
    public static readonly Color AmberSoft = Color.Parse("#fff4d6");
    public static readonly Color Blue = Color.Parse("#2a63c9");
    public static readonly Color Paper = Colors.White;
    public static readonly Color Paper2 = Color.Parse("#f7f8f9");
    public static readonly Color TermBg = Color.Parse("#15181c");
    public static readonly Color TermFg = Color.Parse("#d8d5ca");

    public override void Initialize()
    {
        Styles.Add(new FluentTheme());
        RequestedThemeVariant = ThemeVariant.Light;
    }

    public override void OnFrameworkInitializationCompleted()
    {
        if (ApplicationLifetime is IClassicDesktopStyleApplicationLifetime desktop)
            desktop.MainWindow = new MainWindow();
        base.OnFrameworkInitializationCompleted();
    }
}

/// <summary>调色板 + 一组小工厂：所有页面共用，保证版式一致。</summary>
internal static class Look
{
    public static readonly FontFamily Mono = new("Noto Sans Mono, DejaVu Sans Mono, monospace");
    public static readonly FontFamily Sans = new("Noto Sans CJK SC, Noto Sans, DejaVu Sans, sans-serif");

    public static SolidColorBrush Brush(Color c) => new(c);

    public static TextBlock Text(string text, double size = 13, Color? color = null,
                                 bool bold = false, bool mono = false) => new()
    {
        Text = text,
        FontSize = size,
        FontFamily = mono ? Mono : Sans,
        FontWeight = bold ? FontWeight.SemiBold : FontWeight.Normal,
        Foreground = new SolidColorBrush(color ?? App.Ink),
        TextWrapping = TextWrapping.NoWrap,
        VerticalAlignment = VerticalAlignment.Center,
    };

    public static TextBlock Label(string text) => Text(text, 11, App.Ink3, bold: true);

    public static Border Card(Control child, double pad = 16) => new()
    {
        Background = new SolidColorBrush(App.Paper),
        BorderBrush = new SolidColorBrush(App.Line),
        BorderThickness = new Thickness(1),
        CornerRadius = new CornerRadius(10),
        Padding = new Thickness(pad),
        Child = child,
    };

    public static StackPanel H(double spacing = 8, params Control[] children)
    {
        var s = new StackPanel { Orientation = Orientation.Horizontal, Spacing = spacing };
        foreach (var c in children) s.Children.Add(c);
        return s;
    }

    public static StackPanel V(double spacing = 8, params Control[] children)
    {
        var s = new StackPanel { Spacing = spacing };
        foreach (var c in children) s.Children.Add(c);
        return s;
    }

    public static Border Badge(string text, Color? back = null, Color? fg = null)
    {
        var b = back ?? App.Paper2;
        var f = fg ?? App.Ink2;
        return new Border
        {
            Background = new SolidColorBrush(b),
            CornerRadius = new CornerRadius(999),
            Padding = new Thickness(8, 2, 8, 2),
            VerticalAlignment = VerticalAlignment.Center,
            Child = Text(text, 10.5, f),
        };
    }

    public static Button Btn(string text, Action onClick, Color? tone = null)
    {
        var b = new Button
        {
            Content = text,
            FontFamily = Sans,
            FontSize = 13,
            Padding = new Thickness(14, 7, 14, 7),
            Background = new SolidColorBrush(tone ?? App.Paper2),
            Foreground = new SolidColorBrush(tone is null ? App.Ink : Colors.White),
            BorderBrush = new SolidColorBrush(tone ?? App.Line),
            BorderThickness = new Thickness(1),
            CornerRadius = new CornerRadius(8),
            HorizontalAlignment = HorizontalAlignment.Left,
            VerticalAlignment = VerticalAlignment.Center,
        };
        b.Click += (_, _) => onClick();
        return b;
    }

    public static TextBox Box(string text, string watermark = "", Action<string>? changed = null, double width = 260)
    {
        var t = new TextBox
        {
            Text = text,
            PlaceholderText = watermark,
            FontFamily = Sans,
            FontSize = 13,
            Width = width,
            MinHeight = 32,
            VerticalContentAlignment = VerticalAlignment.Center,
            HorizontalAlignment = HorizontalAlignment.Left,
        };
        if (changed is not null) t.TextChanged += (_, _) => changed(t.Text ?? "");
        return t;
    }

    public static ComboBox Select(IList<string> items, int index, Action<int>? changed = null, double width = 220)
    {
        var c = new ComboBox
        {
            ItemsSource = items,
            SelectedIndex = index < 0 ? 0 : index,
            FontFamily = Sans,
            FontSize = 13,
            MinHeight = 32,
            Width = width,
            VerticalAlignment = VerticalAlignment.Center,
            HorizontalAlignment = HorizontalAlignment.Left,
        };
        if (changed is not null) c.SelectionChanged += (_, _) => changed(c.SelectedIndex);
        return c;
    }

    public static CheckBox Check(string text, bool on, Action<bool>? changed = null)
    {
        var c = new CheckBox
        {
            Content = text,
            IsChecked = on,
            FontFamily = Sans,
            FontSize = 13,
            VerticalAlignment = VerticalAlignment.Center,
        };
        if (changed is not null) c.IsCheckedChanged += (_, _) => changed(c.IsChecked == true);
        return c;
    }

    public static Slider Range(double min, double max, double value, Action<double>? changed = null,
                               double width = 220, double tick = 1)
    {
        var s = new Slider
        {
            Minimum = min,
            Maximum = max,
            TickFrequency = tick,
            IsSnapToTickEnabled = true,
            Value = Math.Clamp(value, min, max),
            Width = width,
            VerticalAlignment = VerticalAlignment.Center,
            HorizontalAlignment = HorizontalAlignment.Left,
        };
        if (changed is not null)
            s.PropertyChanged += (_, e) =>
            {
                if (e.Property == Slider.ValueProperty) changed(s.Value);
            };
        return s;
    }

    public static ProgressBar Progress() => new()
    {
        Maximum = 100,
        Value = 0,
        Height = 8,
        CornerRadius = new CornerRadius(4),
        VerticalAlignment = VerticalAlignment.Center,
        HorizontalAlignment = HorizontalAlignment.Stretch,
    };

    /// <summary>进度条占满一行，右边挂百分比/阶段文字。</summary>
    public static Grid ProgressRow(ProgressBar bar, TextBlock? label = null)
    {
        var g = new Grid { ColumnDefinitions = new ColumnDefinitions("*,Auto"), ColumnSpacing = 10 };
        g.Children.Add(bar);
        if (label is not null)
        {
            Grid.SetColumn(label, 1);
            g.Children.Add(label);
        }
        return g;
    }

    public static Border Notice(string text, Color tone, Color toneSoft)
    {
        var b = new Border
        {
            Background = new SolidColorBrush(toneSoft),
            CornerRadius = new CornerRadius(8),
            Padding = new Thickness(10, 6, 10, 6),
            Child = Text(text, 12, tone),
        };
        return b;
    }

    public static string HumanSize(double bytes)
    {
        string[] units = ["B", "KB", "MB", "GB"];
        var v = bytes;
        var i = 0;
        while (v >= 1024 && i < units.Length - 1) { v /= 1024; i++; }
        return $"{v:0.#} {units[i]}";
    }
}
