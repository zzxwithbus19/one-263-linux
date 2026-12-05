using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.ApplicationLifetimes;
using Avalonia.Controls.Primitives;
using Avalonia.Input;
using Avalonia.Interactivity;
using Avalonia.Layout;
using Avalonia.Media;
using Avalonia.Styling;
using Avalonia.Themes.Fluent;

namespace Mc263.Launcher;

/// <summary>
/// 深色主题：窗口近黑、卡片略亮，强调色在启动时按系统 / Noctalia 色板自动识别（见 Palette.cs），
/// 跟右下角那块终端日志连成一片。
/// 颜色都集中在这里；Fluent 的默认控件（输入框 / 下拉 / 滑块 / 复选 / 进度条）靠 Initialize
/// 里的资源覆盖跟着变，页面里不要再写死颜色。
/// </summary>
public sealed class App : Application
{
    // ---- 底色 ----
    public static readonly Color Paper = Color.Parse("#0e1113");   // 窗口
    public static readonly Color Panel = Color.Parse("#161a1e");   // 卡片
    public static readonly Color Paper2 = Color.Parse("#1c2227");  // 输入框 / 次要按钮
    public static readonly Color Hover = Color.Parse("#232a30");   // 悬停
    public static readonly Color Hover2 = Color.Parse("#2a323a");  // 按下
    public static readonly Color Line = Color.Parse("#272d33");
    public static readonly Color Line2 = Color.Parse("#39424a");

    // ---- 前景 ----
    public static readonly Color Ink = Color.Parse("#e7ebed");
    public static readonly Color Ink2 = Color.Parse("#a4adb4");
    public static readonly Color Ink3 = Color.Parse("#6e777e");
    public static readonly Color OnAccent = Color.Parse("#f2f6f2");   // 品牌标里的小方块

    // ---- 强调：启动时识别（Noctalia 色板 → KDE → GNOME → 默认蓝）----
    public static Color Accent { get; private set; } = ThemeProbe.Default;
    public static Color AccentHover { get; private set; } = ThemeProbe.Default;
    public static Color AccentSoft { get; private set; } = Color.Parse("#16202c");
    /// <summary>强调色的来源，设置页「关于」里会显示。</summary>
    public static string AccentFrom { get; private set; } = "默认蓝";

    public static readonly Color Red = Color.Parse("#ef7369");
    public static readonly Color RedSoft = Color.Parse("#2b1618");
    public static readonly Color Amber = Color.Parse("#e6b45c");
    public static readonly Color AmberSoft = Color.Parse("#2a2214");
    public static readonly Color Blue = Color.Parse("#7fa9f6");

    // ---- 终端 ----
    public static readonly Color TermBg = Color.Parse("#0a0c0e");
    public static readonly Color TermFg = Color.Parse("#d8d4c7");

    public override void Initialize()
    {
        RequestedThemeVariant = ThemeVariant.Dark;
        Styles.Add(new FluentTheme());

        var pick = ThemeProbe.Detect();
        var accent = Readable(pick.Primary ?? ThemeProbe.Default);
        Accent = accent;
        AccentHover = Mix(accent, Colors.White, 0.16);
        AccentSoft = Mix(accent, Panel, 0.86);
        AccentFrom = pick.Kind == "palette" ? $"色板 {pick.Detail}" : pick.Detail;

        Theme();
        Styles.Add(ControlSizes());
    }

    /// <summary>纯色混合，t=0 取 a，t=1 取 b。</summary>
    public static Color Mix(Color a, Color b, double t)
    {
        byte Ch(byte x, byte y) => (byte)Math.Round(x + (y - x) * t);
        return Color.FromArgb(a.A, Ch(a.R, b.R), Ch(a.G, b.G), Ch(a.B, b.B));
    }

    /// <summary>HSL 亮度，跟 Qt 的 QColor::lightness() 一个口径。</summary>
    public static double Luma(Color c) =>
        (Math.Max(c.R, Math.Max(c.G, c.B)) + Math.Min(c.R, Math.Min(c.G, c.B))) / 2.0 / 255.0;

    /// <summary>深底上的强调色别太暗，暗了就往上提（对应 Qt 那边的 accent.lighter(115)）。</summary>
    private static Color Readable(Color c)
    {
        for (var i = 0; i < 4 && Luma(c) < 0.42; i++) c = Mix(c, Colors.White, 0.18);
        return c;
    }

    /// <summary>强调色底上的字：亮色用深字，暗色用白字。</summary>
    public static Color InkFor(Color c) => Luma(c) > 0.58 ? Color.Parse("#0b1710") : Colors.White;

    /// <summary>覆盖 Fluent 的主题资源：强调色、输入/下拉/滑块的各状态颜色、圆角。</summary>
    private static void Theme()
    {
        var r = Current!.Resources;

        void Brush(string key, Color c) => r[key] = new SolidColorBrush(c);
        void Col(string key, Color c) => r[key] = c;

        Col("SystemAccentColor", Accent);
        Col("SystemAccentColorDark1", Mix(Accent, Colors.Black, 0.12));
        Col("SystemAccentColorDark2", Mix(Accent, Colors.Black, 0.26));
        Col("SystemAccentColorDark3", Mix(Accent, Colors.Black, 0.40));
        Col("SystemAccentColorLight1", Mix(Accent, Colors.White, 0.12));
        Col("SystemAccentColorLight2", Mix(Accent, Colors.White, 0.26));
        Col("SystemAccentColorLight3", Mix(Accent, Colors.White, 0.40));
        r["ControlCornerRadius"] = new CornerRadius(8);

        // 输入框
        Brush("TextControlBackground", Paper2);
        Brush("TextControlBackgroundPointerOver", Hover);
        Brush("TextControlBackgroundFocused", Paper2);
        Brush("TextControlBackgroundDisabled", Paper);
        Brush("TextControlBorderBrush", Line2);
        Brush("TextControlBorderBrushPointerOver", Color.Parse("#4a545e"));
        Brush("TextControlBorderBrushFocused", Accent);
        Brush("TextControlBorderBrushDisabled", Line);
        Brush("TextControlForeground", Ink);
        Brush("TextControlForegroundPointerOver", Ink);
        Brush("TextControlForegroundFocused", Ink);
        Brush("TextControlForegroundDisabled", Ink3);
        Brush("TextControlPlaceholderForeground", Ink3);
        Brush("TextControlPlaceholderForegroundPointerOver", Ink3);
        Brush("TextControlPlaceholderForegroundFocused", Ink3);
        Brush("TextControlPlaceholderForegroundDisabled", Ink3);
        Brush("TextControlSelectionHighlightColor", Accent);

        // 下拉（收起状态 + 弹出列表）
        Brush("ComboBoxBackground", Paper2);
        Brush("ComboBoxBackgroundPointerOver", Hover);
        Brush("ComboBoxBackgroundPressed", Hover2);
        Brush("ComboBoxBackgroundDisabled", Paper);
        Brush("ComboBoxBorderBrush", Line2);
        Brush("ComboBoxBorderBrushPointerOver", Color.Parse("#4a545e"));
        Brush("ComboBoxBorderBrushPressed", Color.Parse("#4a545e"));
        Brush("ComboBoxBorderBrushDisabled", Line);
        Brush("ComboBoxForeground", Ink);
        Brush("ComboBoxForegroundPointerOver", Ink);
        Brush("ComboBoxForegroundPressed", Ink);
        Brush("ComboBoxForegroundDisabled", Ink3);
        Brush("ComboBoxDropDownBackground", Panel);
        Brush("ComboBoxDropDownBorderBrush", Line2);
        Brush("ComboBoxDropDownForeground", Ink);
        Brush("ComboBoxDropDownBackgroundPointerOver", Hover);
        Brush("ComboBoxItemBackgroundPointerOver", Hover);
        Brush("ComboBoxItemBackgroundSelected", AccentSoft);
        Brush("ComboBoxItemBackgroundSelectedPointerOver", Mix(Accent, Panel, 0.78));
        Brush("ComboBoxItemBackgroundSelectedPressed", Mix(Accent, Panel, 0.72));
        Brush("ComboBoxItemForeground", Ink);
        Brush("ComboBoxItemForegroundPointerOver", Ink);
        Brush("ComboBoxItemForegroundSelected", Accent);
        Brush("ComboBoxItemForegroundSelectedPointerOver", Accent);
        Brush("ComboBoxItemForegroundSelectedPressed", Accent);

        // 滑块
        Brush("SliderTrackFill", Hover2);
        Brush("SliderTrackValueFill", Accent);
        Brush("SliderTrackFillPointerOver", Line2);
        Brush("SliderTrackValueFillPointerOver", Accent);
        Brush("SliderThumbBackground", Ink);
        Brush("SliderThumbBackgroundPointerOver", Colors.White);
        Brush("SliderThumbBorderBrush", Accent);

        // 复选
        Brush("CheckBoxCheckBackgroundFillUnchecked", Paper2);
        Brush("CheckBoxCheckBackgroundFillUncheckedPointerOver", Hover);
        Brush("CheckBoxCheckBorderBrushUnchecked", Line2);
        Brush("CheckBoxCheckBorderBrushUncheckedPointerOver", Accent);

        // 进度条
        Brush("ProgressBarBackground", Hover2);
        Brush("ProgressBarForeground", Accent);

        // 页签（资源页）
        Brush("TabItemForeground", Ink2);
        Brush("TabItemForegroundPointerOver", Ink);
        Brush("TabItemForegroundSelected", Accent);
        Brush("TabItemForegroundSelectedPointerOver", Accent);
        Brush("TabItemBackground", Colors.Transparent);
        Brush("TabItemBackgroundPointerOver", Hover);
        Brush("TabItemBackgroundSelected", AccentSoft);
        Brush("TabItemBackgroundSelectedPointerOver", AccentSoft);
        r["TabItemCornerRadius"] = new CornerRadius(8);
    }

    /// <summary>尺寸与字体：Fluent 资源管颜色，这里管高度 / 内边距 / 字号，页面里就不用一只只调。</summary>
    private static Styles ControlSizes()
    {
        var all = new Styles();

        var box = new Style(x => x.OfType<TextBox>());
        box.Setters.Add(new Setter(TemplatedControl.CornerRadiusProperty, new CornerRadius(8)));
        box.Setters.Add(new Setter(TemplatedControl.MinHeightProperty, 34.0));
        box.Setters.Add(new Setter(TemplatedControl.PaddingProperty, new Thickness(10, 0, 10, 0)));
        box.Setters.Add(new Setter(TemplatedControl.FontSizeProperty, 12.5));
        box.Setters.Add(new Setter(TextBox.VerticalContentAlignmentProperty, VerticalAlignment.Center));
        all.Add(box);

        var combo = new Style(x => x.OfType<ComboBox>());
        combo.Setters.Add(new Setter(TemplatedControl.CornerRadiusProperty, new CornerRadius(8)));
        combo.Setters.Add(new Setter(TemplatedControl.MinHeightProperty, 34.0));
        combo.Setters.Add(new Setter(TemplatedControl.PaddingProperty, new Thickness(10, 0, 8, 0)));
        combo.Setters.Add(new Setter(TemplatedControl.FontSizeProperty, 12.5));
        all.Add(combo);

        var check = new Style(x => x.OfType<CheckBox>());
        check.Setters.Add(new Setter(TemplatedControl.FontSizeProperty, 12.5));
        check.Setters.Add(new Setter(TemplatedControl.CornerRadiusProperty, new CornerRadius(4)));
        all.Add(check);

        var bar = new Style(x => x.OfType<ProgressBar>());
        bar.Setters.Add(new Setter(ProgressBar.MinHeightProperty, 8.0));
        bar.Setters.Add(new Setter(TemplatedControl.CornerRadiusProperty, new CornerRadius(4)));
        all.Add(bar);

        var tab = new Style(x => x.OfType<TabItem>());
        tab.Setters.Add(new Setter(TemplatedControl.FontSizeProperty, 12.5));
        tab.Setters.Add(new Setter(TemplatedControl.PaddingProperty, new Thickness(10, 4, 10, 4)));
        tab.Setters.Add(new Setter(TemplatedControl.MinHeightProperty, 32.0));
        tab.Setters.Add(new Setter(TemplatedControl.CornerRadiusProperty, new CornerRadius(8)));
        all.Add(tab);

        var tabControl = new Style(x => x.OfType<TabControl>());
        tabControl.Setters.Add(new Setter(TemplatedControl.PaddingProperty, new Thickness(0)));
        tabControl.Setters.Add(new Setter(TemplatedControl.BackgroundProperty, Brushes.Transparent));
        all.Add(tabControl);

        return all;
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
        Background = new SolidColorBrush(App.Panel),
        BorderBrush = new SolidColorBrush(App.Line),
        BorderThickness = new Thickness(1),
        CornerRadius = new CornerRadius(12),
        Padding = new Thickness(pad),
        Child = child,
        BoxShadow = new BoxShadows(new BoxShadow
        {
            OffsetY = 1,
            Blur = 2,
            Color = Color.FromArgb(70, 0, 0, 0),
        }),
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

    /// <summary>按钮自己管悬停/按下：颜色是直接设在控件上的，Fluent 的悬停样式盖不过去。</summary>
    public static Button Btn(string text, Action onClick, Color? tone = null)
    {
        var normal = new SolidColorBrush(tone ?? App.Paper2);
        var hover = new SolidColorBrush(tone is null ? App.Hover : App.Mix(tone.Value, Colors.White, 0.14));
        var press = new SolidColorBrush(tone is null ? App.Hover2 : App.Mix(tone.Value, Colors.Black, 0.16));

        var b = new Button
        {
            Content = text,
            FontFamily = Sans,
            FontSize = 13,
            Padding = new Thickness(14, 7, 14, 7),
            Background = normal,
            Foreground = new SolidColorBrush(tone is null ? App.Ink : App.InkFor(tone.Value)),
            BorderBrush = new SolidColorBrush(tone ?? App.Line),
            BorderThickness = new Thickness(1),
            CornerRadius = new CornerRadius(8),
            HorizontalAlignment = HorizontalAlignment.Left,
            VerticalAlignment = VerticalAlignment.Center,
        };
        b.PointerEntered += (_, _) => { if (b.IsEnabled) b.Background = hover; };
        b.PointerExited += (_, _) => { b.Background = normal; };
        b.AddHandler(InputElement.PointerPressedEvent,
            (_, _) => { if (b.IsEnabled) b.Background = press; }, RoutingStrategies.Direct);
        b.AddHandler(InputElement.PointerReleasedEvent,
            (_, _) => { if (b.IsEnabled) b.Background = hover; }, RoutingStrategies.Direct);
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
            Width = width,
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
