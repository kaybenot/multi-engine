using System.Collections.Concurrent;
using System.Net;
using System.Net.Sockets;
using System.Text;
using System.Text.Json.Nodes;

namespace MultiEngine.Tests;

/// <summary>A tiny HTTP/1.1 server on 127.0.0.1 for tests (services, JWKS, webhooks): one request per connection.</summary>
internal sealed class TestHttpServer : IDisposable
{
    public sealed record Request(string Method, string Path, string Query, IReadOnlyDictionary<string, string> Headers, string Body)
    {
        public JsonObject? Json => Body.Length > 0 ? JsonNode.Parse(Body) as JsonObject : null;
        public Dictionary<string, string> Form => Body.Split('&', StringSplitOptions.RemoveEmptyEntries)
            .Select(p => p.Split('=', 2)).ToDictionary(p => Uri.UnescapeDataString(p[0]), p => Uri.UnescapeDataString(p.Length > 1 ? p[1].Replace('+', ' ') : ""));
    }

    private readonly TcpListener _listener = new(IPAddress.Loopback, 0);
    private readonly CancellationTokenSource _stop = new();
    private readonly Func<Request, (int Status, string Body)> _handle;

    public TestHttpServer(Func<Request, (int Status, string Body)> handle)
    {
        _handle = handle;
        _listener.Start();
        _ = Task.Run(LoopAsync);
    }

    public string Url => $"http://127.0.0.1:{((IPEndPoint)_listener.LocalEndpoint).Port}";
    public ConcurrentQueue<Request> Requests { get; } = new();

    public static (int, string) Json(JsonNode node, int status = 200) => (status, node.ToJsonString());

    private async Task LoopAsync()
    {
        while (!_stop.IsCancellationRequested)
        {
            TcpClient client;
            try { client = await _listener.AcceptTcpClientAsync(_stop.Token); }
            catch (Exception) { return; }
            _ = Task.Run(() => ServeAsync(client));
        }
    }

    private async Task ServeAsync(TcpClient client)
    {
        using (client)
        using (var stream = client.GetStream())
        {
            var data = new List<byte>();
            var buffer = new byte[16384];
            int headerEnd = -1, contentLength = 0;
            while (true)
            {
                int n = await stream.ReadAsync(buffer);
                if (n == 0) return;
                data.AddRange(buffer.AsSpan(0, n).ToArray());
                string text = Encoding.UTF8.GetString(data.ToArray());
                if (headerEnd < 0 && (headerEnd = text.IndexOf("\r\n\r\n", StringComparison.Ordinal)) >= 0)
                    foreach (string line in text[..headerEnd].Split("\r\n").Skip(1))
                        if (line.StartsWith("Content-Length:", StringComparison.OrdinalIgnoreCase)) contentLength = int.Parse(line[15..].Trim());
                if (headerEnd >= 0 && Encoding.UTF8.GetByteCount(text) - headerEnd - 4 >= contentLength) break;
            }
            string all = Encoding.UTF8.GetString(data.ToArray());
            string[] lines = all[..headerEnd].Split("\r\n");
            string[] first = lines[0].Split(' ');
            var headers = lines.Skip(1).Select(l => l.Split(':', 2)).Where(p => p.Length == 2)
                               .ToDictionary(p => p[0].Trim().ToLowerInvariant(), p => p[1].Trim());
            string target = first[1];
            int q = target.IndexOf('?');
            var request = new Request(first[0], q < 0 ? target : target[..q], q < 0 ? "" : target[(q + 1)..], headers, all[(headerEnd + 4)..]);
            Requests.Enqueue(request);
            (int status, string body) = (500, "{}");
            try { (status, body) = _handle(request); }
            catch (Exception ex) { body = new JsonObject { ["error"] = ex.Message }.ToJsonString(); }
            byte[] bytes = Encoding.UTF8.GetBytes(body);
            byte[] head = Encoding.ASCII.GetBytes($"HTTP/1.1 {status} X\r\nContent-Type: application/json\r\nContent-Length: {bytes.Length}\r\nConnection: close\r\n\r\n");
            await stream.WriteAsync(head);
            await stream.WriteAsync(bytes);
        }
    }

    public void Dispose()
    {
        _stop.Cancel();
        _listener.Stop();
    }
}
