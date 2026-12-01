// Interop harness: a real LunaLink 1.1.3 master that checks the C node end to end.
// Prints one PASS/FAIL line per check and exits 0 only if all pass.
// Prints "RESTART_NODE" when the orchestrator should restart the node (check 6).
using System.Collections.Concurrent;
using LunaLink;
using Microsoft.Extensions.Logging;
using Microsoft.Extensions.Options;

var nodeId = Environment.GetEnvironmentVariable("NODE_ID") ?? "esp32-demo-node";
var port = int.Parse(Environment.GetEnvironmentVariable("PORT") ?? "7788");
var temperatureId = Guid.Parse("a82dfaa9-b4aa-46ad-9b41-91a92f976001");
var setpointId = Guid.Parse("a82dfaa9-b4aa-46ad-9b41-91a92f976003");

var logs = new ConcurrentQueue<string>();
using var factory = LoggerFactory.Create(b => b.SetMinimumLevel(LogLevel.Information).AddProvider(new Capture(logs)));
var callback = new Recorder();
var tracker = new LunaLinkNodeTracker(factory.CreateLogger<LunaLinkNodeTracker>());
var server = new LunaLinkServer(factory.CreateLogger<LunaLinkServer>(),
    Options.Create(new LunaLinkOptions { Port = port, AuthToken = "change-me-local-only" }), tracker, callback);
await server.StartAsync(CancellationToken.None);
Console.WriteLine($"master listening on {port}");

var failures = 0;
void Check(bool ok, string what) { Console.WriteLine($"{(ok ? "PASS" : "FAIL")}  {what}"); if (!ok) failures++; }
async Task<bool> Until(Func<bool> condition, int ms)
{
    var end = DateTime.UtcNow.AddMilliseconds(ms);
    while (!condition()) { if (DateTime.UtcNow > end) return false; await Task.Delay(50); }
    return true;
}

TagWriteCmdMessage Write(Guid tag, double value, string? commandId = null) => new()
{
    TagId = LunaLinkSerializer.GuidToBytes(tag), TagName = "demo", DataType = (byte)LunaLinkDataType.Float64,
    ValueBytes = LunaLinkValueEncoder.Encode(value, LunaLinkDataType.Float64), CommandId = commandId
};

try
{
    // 1. Registration and negotiation
    var registered = await Until(() => tracker.GetNode(nodeId)?.Connection.IsAlive == true, 20000);
    Check(registered && logs.Any(l => l.Contains("negotiated compression=False, max payload=1024")),
        "1 node registers and negotiates no-compression, max payload 1024");
    if (!registered) return Finish();

    // 2. All three tags
    Check(await Until(() => callback.Latest.Count >= 3, 5000), $"2 all three tags arrive ({string.Join(", ", callback.Latest.Keys.Order())})");

    // 3. Setpoint write is applied and temperature follows
    var writeAt = DateTimeOffset.UtcNow;
    var ok = await tracker.SendWriteCommandWithResultAsync(nodeId, Write(setpointId, 30));
    var follows = await Until(() => callback.Latest.TryGetValue("demo.temperature", out var t) && t.Ts > writeAt &&
                                     t.Value is double v && v >= 29.2 && v <= 30.8, 3000);
    Check(ok.Status == LunaLinkWriteStatus.Succeeded && follows, $"3 setpoint 30 -> {ok.Status}, temperature follows: {follows}");

    // 4. Rejected writes
    var meas = await tracker.SendWriteCommandWithResultAsync(nodeId, Write(temperatureId, 50));
    var range = await tracker.SendWriteCommandWithResultAsync(nodeId, Write(setpointId, 150));
    Check(meas.Status == LunaLinkWriteStatus.Failed && range.Status == LunaLinkWriteStatus.Failed,
        $"4 write to measurement -> {meas.Status}, setpoint 150 -> {range.Status}");

    // 5. A repeated command ID is answered from the node's store and not executed again
    var idX = Guid.NewGuid().ToString("N");
    var x1 = await tracker.SendWriteCommandWithResultAsync(nodeId, Write(setpointId, 31, idX));
    var y = await tracker.SendWriteCommandWithResultAsync(nodeId, Write(setpointId, 35));
    var x2 = await tracker.SendWriteCommandWithResultAsync(nodeId, Write(setpointId, 31, idX));
    var checkAt = DateTimeOffset.UtcNow;
    var stays = await Until(() => callback.Latest.TryGetValue("demo.setpoint", out var s) && s.Ts > checkAt, 3000)
                && callback.Latest["demo.setpoint"].Value is double sp && sp == 35;
    Check(x1.Status == LunaLinkWriteStatus.Succeeded && y.Status == LunaLinkWriteStatus.Succeeded &&
          x2.Status == LunaLinkWriteStatus.Succeeded && stays,
        $"5 repeated command ID -> {x2.Status}, setpoint stays 35: {stays}");

    // 6. Restart: one gap, accepted baseline, values continue, nothing stale afterwards
    var restartAt = DateTimeOffset.UtcNow;
    var gapsBefore = callback.Gaps.Count;
    Console.WriteLine("RESTART_NODE");
    var gapSeen = await Until(() => callback.Gaps.Count > gapsBefore, 60000);
    var gapAt = DateTimeOffset.UtcNow;
    var resumed = gapSeen && await Until(() => callback.Received.Any(r => r.At > gapAt && r.Name == "demo.temperature"), 10000);
    var stale = callback.Received.Where(r => r.At >= gapAt && r.Ts < restartAt).ToList();
    Check(gapSeen && resumed && stale.Count == 0 && tracker.GetNode(nodeId)?.SequenceGapCount == 0,
        $"6 restart -> gap {gapSeen}, resumed {resumed}, stale after restart {stale.Count}, gap resolved {tracker.GetNode(nodeId)?.SequenceGapCount == 0}");
}
catch (Exception ex)
{
    Check(false, "harness error: " + ex.Message);
}
return Finish();

int Finish()
{
    server.StopAsync(CancellationToken.None).GetAwaiter().GetResult();
    if (failures > 0 || Environment.GetEnvironmentVariable("DUMP_LOGS") == "1")
        foreach (var line in logs) Console.WriteLine("  master log: " + line);
    Console.WriteLine(failures == 0 ? "ALL PASSED" : $"{failures} FAILED");
    return failures == 0 ? 0 : 1;
}

sealed record Reading(string Name, object? Value, DateTimeOffset Ts, DateTimeOffset At);

sealed class Recorder : ILunaLinkServerCallback
{
    public ConcurrentDictionary<string, Reading> Latest { get; } = new();
    public ConcurrentQueue<Reading> Received { get; } = new();
    public ConcurrentQueue<(long Expected, long Received)> Gaps { get; } = new();

    public Task OnNodeHelloAsync(string nodeId, string nodeName, string remoteEndpoint, CancellationToken ct) => Task.CompletedTask;

    public Task ProcessDataPointAsync(Guid tagId, string? tagName, object? value, LunaLinkQuality quality,
        DateTimeOffset timestamp, LunaLinkDataType dataType)
    {
        var r = new Reading(tagName ?? tagId.ToString(), value, timestamp, DateTimeOffset.UtcNow);
        Latest[r.Name] = r;
        Received.Enqueue(r);
        return Task.CompletedTask;
    }

    public Task<List<LunaLinkTagSnapshot>> GetSnapshotAsync(IEnumerable<Guid>? tagIds, CancellationToken ct) =>
        Task.FromResult(new List<LunaLinkTagSnapshot>());

    public Task OnSequenceGapAsync(string nodeId, long expectedSequence, long receivedSequence, CancellationToken ct)
    {
        Gaps.Enqueue((expectedSequence, receivedSequence));
        Console.WriteLine($"GAP expected={expectedSequence} received={receivedSequence}");
        return Task.CompletedTask;
    }
}

sealed class Capture(ConcurrentQueue<string> q) : ILoggerProvider
{
    public ILogger CreateLogger(string category) => new L(q);
    public void Dispose() { }
    sealed class L(ConcurrentQueue<string> q) : ILogger
    {
        public IDisposable? BeginScope<T>(T s) where T : notnull => null;
        public bool IsEnabled(LogLevel l) => l >= LogLevel.Information;
        public void Log<T>(LogLevel l, EventId e, T s, Exception? ex, Func<T, Exception?, string> f) => q.Enqueue(f(s, ex));
    }
}
