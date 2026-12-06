using Avalonia.Threading;
using System.Text.Json.Nodes;

namespace Mc263.Launcher;

/// <summary>全局状态：最新一次 state 的快照 + 配置。页面只读它，改动走 SetConfigAsync。</summary>
public static class Store
{
    public static JsonObject State { get; private set; } = [];
    public static bool GameRunning { get; set; }

    /// <summary>第一次 state 成功读回来没有。没读到之前别写配置：控件回填会在布局阶段
    /// 补触发一次选中变化，那时写盘等于拿空状态去覆盖用户的 config.json。</summary>
    public static bool Ready { get; private set; }

    /// <summary>状态或配置变了（已在 UI 线程上触发）。</summary>
    public static event Action? Changed;

    public static JsonObject Layout => State["layout"] as JsonObject ?? [];
    public static JsonObject Config => State["config"] as JsonObject ?? [];
    public static JsonArray Versions => State["versions"] as JsonArray ?? [];
    public static JsonArray Javas => State["javas"] as JsonArray ?? [];
    public static JsonObject Resources => State["resources"] as JsonObject ?? [];

    public static string S(JsonNode? n, string key, string def = "")
    {
        var v = n?[key];
        if (v is null) return def;
        return v is JsonValue jv && jv.TryGetValue(out string? s) ? s : v.ToJsonString();
    }

    public static double N(JsonNode? n, string key, double def = 0)
    {
        var v = n?[key];
        return v is JsonValue jv && jv.TryGetValue(out double d) ? d : def;
    }

    public static bool B(JsonNode? n, string key, bool def = false)
    {
        var v = n?[key];
        return v is JsonValue jv && jv.TryGetValue(out bool b) ? b : def;
    }

    public static string CurrentVersionId => S(Config, "versionDir", S(Config, "version"));

    /// <summary>非配置字段变了（比如游戏进程起停）时通知页面刷新；已在 UI 线程上触发。</summary>
    public static void Notify() => Dispatcher.UIThread.Post(() => Changed?.Invoke());

    public static async Task RefreshAsync()
    {
        var r = await Core.RunAsync(null, CancellationToken.None, "state");
        if (r is JsonObject o) { State = o; Ready = true; }
        Dispatcher.UIThread.Post(() => Changed?.Invoke());
    }

    public static async Task SetConfigAsync(JsonObject patch)
    {
        var r = await Core.RunAsync(null, CancellationToken.None, "config", patch.ToJsonString());
        if (!Core.Ok(r)) throw new CoreException(Core.Error(r));
        // 结果节点还挂在 r 下面，直接塞进 State 会报 "node already has a parent"
        if (r["config"] is JsonObject c) State["config"] = c.DeepClone();
        if (r["layout"] is JsonObject l) State["layout"] = l.DeepClone();
        Dispatcher.UIThread.Post(() => Changed?.Invoke());
    }
}
