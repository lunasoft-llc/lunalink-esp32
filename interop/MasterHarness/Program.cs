// Interop harness: a real LunaLink master (built from the sibling LunaLink repo) that checks the C node end to end.
// Prints one PASS/FAIL line per check and exits 0 only if all pass.
//
// SCENARIO selects what runs (the orchestrator starts the node to match):
//   legacy  node with no 2.0 features (protocol 1.x behaviour); restart check, prints "RESTART_NODE" (check 6)
//   rev2    node offers goodbye, lz4-block, browse-v1, events-v1 and master-delta over plain TCP
//   tls     as rev2 over TLS 1.3 with mutual TLS (AuthMode Certificate) and no-crc; CERT_DIR holds server.pfx
//           (password "test") and ca.pem. A second node without a client certificate must be refused.
// In rev2 and tls the harness prints "STOP_NODE" when the orchestrator should stop the node with SIGTERM
// (the node then sends Goodbye), and "BROADCAST_DONE <n>" after sending n master-delta values.
using System.Collections.Concurrent;
using System.Security.Cryptography.X509Certificates;
using LunaLink;
using Microsoft.Extensions.Logging;
using Microsoft.Extensions.Options;

var scenario = Environment.GetEnvironmentVariable("SCENARIO") ?? "legacy";
var useTls = scenario == "tls";

var nodeId = Environment.GetEnvironmentVariable("NODE_ID") ?? "esp32-demo-node";
var port = int.Parse(Environment.GetEnvironmentVariable("PORT") ?? "7788");
var temperatureId = Guid.Parse("a82dfaa9-b4aa-46ad-9b41-91a92f976001");
var setpointId = Guid.Parse("a82dfaa9-b4aa-46ad-9b41-91a92f976003");

var logs = new ConcurrentQueue<string>();
using var factory = LoggerFactory.Create(b => b.SetMinimumLevel(LogLevel.Information).AddProvider(new Capture(logs)));
var callback = new Recorder();
var tracker = new LunaLinkNodeTracker(factory.CreateLogger<LunaLinkNodeTracker>());
var options = new LunaLinkOptions { Port = port, AuthToken = "change-me-local-only" };
ILunaLinkNodeRegistry? registry = null;
if (useTls)
{
    var certDir = Environment.GetEnvironmentVariable("CERT_DIR") ?? "/certs";
    options.UseTls = true;
    options.Certificate = X509CertificateLoader.LoadPkcs12FromFile(Path.Combine(certDir, "server.pfx"), "test");
    options.ClientCertificateRequired = true;
    options.ClientCertificateAuthority = X509CertificateLoader.LoadCertificateFromFile(Path.Combine(certDir, "ca.pem"));
    options.AuthMode = LunaLinkAuthMode.Certificate;
    // the certificate names the node (CN or SAN URI); the registry grants it its tags and the setpoint write
    registry = new LunaLinkInMemoryNodeRegistry([new LunaLinkNodeEntry
    {
        NodeId = nodeId, OwnedTags = [temperatureId.ToString(), setpointId.ToString(), "a82dfaa9-b4aa-46ad-9b41-91a92f976002"],
        WritableTags = [setpointId.ToString()]
    }]);
}
var server = new LunaLinkServer(factory.CreateLogger<LunaLinkServer>(), Options.Create(options), tracker, callback, registry);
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
    if (scenario != "legacy") { await RunRev2(); return Finish(); }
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

async Task RunRev2()
{
    // 1. Registration and negotiation of every 2.0 feature the node offers
    var registered = await Until(() => tracker.GetNode(nodeId)?.Connection.IsAlive == true, 20000);
    var caps = tracker.GetNode(nodeId)?.Connection.PeerCapabilities;
    Check(registered && caps is { Lz4Block: true, Goodbye: true, Browse: true, Events: true, MasterDelta: true },
        $"1 node registers, negotiated lz4-block/goodbye/browse/events/master-delta: {caps}");
    if (!registered) return;
    var conn = tracker.GetNode(nodeId)!.Connection;
    Check(conn.IsTls == useTls && caps!.NoCrc == useTls && (conn.RemoteCertificate != null) == useTls,
        $"1b transport is {(useTls ? "TLS with a client certificate and no-crc" : "plain TCP without no-crc")} (tls={conn.IsTls}, no-crc={caps.NoCrc})");
    Check(await Until(() => callback.Latest.Count >= 3, 5000), "2 all three tags arrive");

    // 3. Browse, one page and one tag per page
    var all = await tracker.BrowseAsync(nodeId);
    var paged = await tracker.BrowseAsync(nodeId, pageSize: 1);
    var setpoint = all.FirstOrDefault(t => t.Name.EndsWith("setpoint", StringComparison.OrdinalIgnoreCase));
    Check(all.Count == 3 && paged.Count == 3 && setpoint is { Writable: true, RangeLow: 0, RangeHigh: 100 } &&
          all.All(t => !string.IsNullOrEmpty(t.Path)),
        $"3 browse -> {all.Count} tags ({string.Join(", ", all.Select(t => t.Path))}), paged {paged.Count}, setpoint writable with range 0..100");

    // 4. Write path still works
    var written = await tracker.SendWriteCommandWithResultAsync(nodeId, Write(setpointId, 33));
    Check(written.Status == LunaLinkWriteStatus.Succeeded, $"4 setpoint write -> {written.Status}");

    // 5. Events: the node publishes one every few seconds; the write above raised one too
    var gotEvent = await Until(() => !callback.Events.IsEmpty, 20000);
    var ev = callback.Events.FirstOrDefault();
    Check(gotEvent && ev != null && ev.Message.Length > 0 && ev.Timestamp.Year >= 2024,
        $"5 event received: '{ev?.Message}' severity {ev?.Severity} category {ev?.Category}");
    if (ev != null)
    {
        var acked = await tracker.SendEventAckAsync(nodeId, new LunaLinkEventAck(ev.EventId, "harness", DateTimeOffset.UtcNow, "interop"));
        Check(acked, "5b EventAck sent (the node logs it)");
    }

    // 6. master-delta: a batch large and repetitive enough that the master compresses it
    var now = DateTimeOffset.UtcNow.ToUnixTimeMilliseconds();
    var items = Enumerable.Range(0, 12).Select(i => new TagDeltaItem
    {
        TagId = LunaLinkSerializer.GuidToBytes(i % 2 == 0 ? setpointId : temperatureId),
        ValueBytes = LunaLinkValueEncoder.Encode(20.0 + i, LunaLinkDataType.Float64),
        Quality = (byte)LunaLinkQuality.Good, TimestampMs = now + i, DataType = (byte)LunaLinkDataType.Float64,
        TagName = "Demo/Boiler/Setpoint/with/a/long/repetitive/name/so/that/lz4/has/something/to/find"
    }).ToArray();
    var probe = new TagDeltaMessage { Deltas = items, BatchTimestampMs = now };
    var (probePayload, probeFlags) = LunaLinkSerializer.Serialize(probe, conn.PeerCapabilities);
    Check((probeFlags & LunaLinkFlags.Compressed) != 0, $"6 master-delta batch compresses ({probePayload.Length} bytes on the wire, flags {probeFlags})");
    await tracker.BroadcastTagDeltaAsync(probe, sourceNodeId: null, onlyMasterDeltaNodes: true);
    Console.WriteLine($"BROADCAST_DONE {items.Length}");

    // 7. Heartbeat carries the node clock (TimestampMs)
    var hb = await Until(() => callback.Heartbeats.Any(h => h.TimestampMs > 0), 20000);
    Check(hb, $"7 heartbeat with TimestampMs ({callback.Heartbeats.LastOrDefault()?.TimestampMs})");

    // 8. TLS only: a node without a client certificate must not get in
    if (useTls)
    {
        await Task.Delay(6000);
        Check(tracker.GetNode("nocert-node") == null, "8 a node without a client certificate is refused");
    }

    // 9. Planned stop: Goodbye, not a lost connection
    Console.WriteLine("STOP_NODE");
    var bye = await Until(() => callback.Disconnects.Any(d => d.NodeId == nodeId), 30000);
    var reason = callback.Disconnects.LastOrDefault(d => d.NodeId == nodeId).Reason;
    Check(bye && reason == LunaLinkDisconnectReason.Goodbye, $"9 node stop -> disconnect reason {reason}");
}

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
    public ConcurrentQueue<LunaLinkEvent> Events { get; } = new();
    public ConcurrentQueue<HeartbeatMessage> Heartbeats { get; } = new();
    public ConcurrentQueue<(string NodeId, LunaLinkDisconnectReason Reason)> Disconnects { get; } = new();

    public Task OnNodeHeartbeatAsync(string nodeId, HeartbeatMessage heartbeat, CancellationToken ct)
    {
        Heartbeats.Enqueue(heartbeat);
        return Task.CompletedTask;
    }

    public Task OnNodeDisconnectedAsync(string nodeId, LunaLinkDisconnectReason reason, CancellationToken ct)
    {
        Disconnects.Enqueue((nodeId, reason));
        return Task.CompletedTask;
    }

    public Task ProcessEventsAsync(string nodeId, IReadOnlyList<LunaLinkEvent> events, CancellationToken ct)
    {
        foreach (var e in events) Events.Enqueue(e);
        return Task.CompletedTask;
    }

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
