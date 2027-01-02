using System.Diagnostics;
using System.Net;

namespace MultiEngine.Tools;

/// <summary>
/// <c>Engine.Tools serve</c>: a game's Web build on a small web server that only this computer can reach, with the headers
/// browsers ask for before they allow threads. For trying a build (the editor's Build And Run), not for players.
/// </summary>
internal static class WebServe
{
    public static async Task<int> RunAsync(string folder, int? port, bool threads, bool open, CancellationToken stop = default, Action<string>? started = null)
    {
        folder = Path.TrimEndingDirectorySeparator(Path.GetFullPath(folder));
        if (!File.Exists(Path.Combine(folder, "index.html")))
        {
            Console.Error.WriteLine($"{folder}: no index.html (a Web build: Builds/Web/<Game>)");
            return 1;
        }
        HttpListener? listener = null;
        string address = "";
        // without --port: the first free one from 8000 on
        for (int p = port ?? 8000, last = port ?? 8099; listener == null; ++p)
        {
            address = $"http://localhost:{p}/";
            var candidate = new HttpListener();
            candidate.Prefixes.Add(address);
            try
            {
                candidate.Start();
                listener = candidate;
            }
            catch (HttpListenerException e)
            {
                candidate.Close();
                if (p < last) continue;
                Console.Error.WriteLine($"Cannot listen on port {p}: {e.Message}");
                return 1;
            }
        }
        using var stopping = stop.Register(listener.Stop);
        Console.WriteLine($"{address}  ({folder})");
        started?.Invoke(address);
        if (open)
        {
            try { Process.Start(new ProcessStartInfo(address) { UseShellExecute = true }); }
            catch (Exception e) { Console.WriteLine($"Open {address} in a browser with WebGPU (none could be started: {e.Message})"); }
        }
        while (true)
        {
            HttpListenerContext context;
            try { context = await listener.GetContextAsync(); }
            catch (Exception) when (!listener.IsListening) { return 0; }
            catch (HttpListenerException) { continue; }
            _ = AnswerAsync(context, folder, threads);
        }
    }

    private static async Task AnswerAsync(HttpListenerContext context, string folder, bool threads)
    {
        var response = context.Response;
        try
        {
            if (threads)
            {
                response.Headers["Cross-Origin-Opener-Policy"] = "same-origin";
                response.Headers["Cross-Origin-Embedder-Policy"] = "require-corp";
            }
            response.Headers["Cache-Control"] = "no-cache";  // a new build is seen at once
            string path = Uri.UnescapeDataString(context.Request.Url?.AbsolutePath ?? "/").TrimStart('/');
            if (path.Length == 0 || path.EndsWith('/')) path += "index.html";
            string file = Path.GetFullPath(Path.Combine(folder, path));
            if (context.Request.HttpMethod is not ("GET" or "HEAD"))
            {
                response.StatusCode = 405;
            }
            else if (!file.StartsWith(folder + Path.DirectorySeparatorChar, StringComparison.Ordinal) || !File.Exists(file))
            {
                response.StatusCode = 404;
            }
            else
            {
                await using var stream = new FileStream(file, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
                response.ContentType = ContentType(Path.GetExtension(file));
                response.ContentLength64 = stream.Length;
                if (context.Request.HttpMethod == "GET") await stream.CopyToAsync(response.OutputStream);
            }
            response.Close();
        }
        catch (Exception)  // the page went away, or the file did
        {
            response.Abort();
        }
    }

    private static string ContentType(string extension) => extension.ToLowerInvariant() switch
    {
        ".html" => "text/html; charset=utf-8",
        ".js" or ".mjs" => "text/javascript; charset=utf-8",
        ".json" => "application/json",
        ".css" => "text/css; charset=utf-8",
        ".wasm" => "application/wasm",
        ".png" => "image/png",
        ".svg" => "image/svg+xml",
        _ => "application/octet-stream",
    };
}
