using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.ApplicationLifetimes;
using Avalonia.Media;
using Avalonia.Styling;
using Avalonia.Themes.Fluent;

namespace Mc263.Shot;

public sealed class App : Application
{
    public static readonly Color Ink = Color.Parse("#15191e");
    public static readonly Color Ink2 = Color.Parse("#4a5158");
    public static readonly Color Ink3 = Color.Parse("#7b838b");
    public static readonly Color Line = Color.Parse("#e6e8eb");
    public static readonly Color Green = Color.Parse("#2f8f46");
    public static readonly Color GreenSoft = Color.Parse("#e6f3e9");
    public static readonly Color Paper = Colors.White;
    public static readonly Color Paper2 = Color.Parse("#f7f8f9");
    public static readonly Color TermBg = Color.Parse("#15181c");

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

internal static class Look
{
    public static readonly FontFamily Mono = new("Noto Sans Mono, DejaVu Sans Mono, monospace");
    public static readonly FontFamily Sans = new("Noto Sans CJK SC, Noto Sans, DejaVu Sans, sans-serif");

    public static TextBlock Text(string text, double size = 13, Color? color = null,
                                 bool bold = false, bool mono = false) => new()
    {
        Text = text,
        FontSize = size,
        FontFamily = mono ? Mono : Sans,
        FontWeight = bold ? FontWeight.SemiBold : FontWeight.Normal,
        Foreground = new SolidColorBrush(color ?? App.Ink),
        TextWrapping = TextWrapping.NoWrap,
    };

    // 小标题：灰色 11px，全大写的感觉靠字号和颜色压住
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
}
