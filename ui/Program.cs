using Avalonia;
using Avalonia.Headless;
using Avalonia.Media.Imaging;
using Avalonia.Threading;

namespace Mc263.Shot;

internal static class Program
{
    // --export <文件> 走离屏渲染：不弹窗口，直接把窗口内容存成 PNG
    [STAThread]
    public static int Main(string[] args)
    {
        var export = ArgValue(args, "--export");
        if (export is null)
        {
            AppBuilder.Configure<App>().UsePlatformDetect().StartWithClassicDesktopLifetime(args);
            return 0;
        }

        // 离屏：UseHeadlessDrawing=false 才会真的走 Skia 画图，截出来不是空白。
        // 这里不能再叠 UsePlatformDetect —— 窗口平台只能选一个。
        AppBuilder.Configure<App>()
            .UseHeadless(new AvaloniaHeadlessPlatformOptions { UseHeadlessDrawing = false })
            .UseSkia()
            .SetupWithoutStarting();

        var window = new MainWindow();
        window.Show();
        Dispatcher.UIThread.RunJobs();

        using var frame = window.CaptureRenderedFrame();
        if (frame is null)
        {
            Console.Error.WriteLine("离屏渲染失败：没有拿到画面");
            return 1;
        }

        frame.Save(export, PngBitmapEncoderOptions.Default);
        Console.WriteLine($"已导出 {export}（{frame.PixelSize.Width}x{frame.PixelSize.Height}）");
        return 0;
    }

    private static string? ArgValue(string[] args, string name)
    {
        for (var i = 0; i < args.Length - 1; i++)
            if (args[i] == name) return args[i + 1];
        return null;
    }
}
