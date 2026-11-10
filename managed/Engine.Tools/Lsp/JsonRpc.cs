using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;

namespace MultiEngine.Tools.Lsp;

/// <summary>An error returned to the client as a JSON-RPC error response.</summary>
internal sealed class RpcException : Exception
{
    public int Code { get; }
    public RpcException(int code, string message) : base(message) { Code = code; }

    public const int ParseError = -32700;
    public const int InvalidRequest = -32600;
    public const int MethodNotFound = -32601;
    public const int InvalidParams = -32602;
    public const int InternalError = -32603;
    public const int ServerNotInitialized = -32002;
    public const int RequestCancelled = -32800;
    public const int ContentModified = -32801;
}

/// <summary>
/// JSON-RPC 2.0 over a byte stream with LSP framing ("Content-Length: N\r\n\r\n" + UTF-8 JSON).
/// Reading happens on the caller's thread; writing is thread-safe.
/// </summary>
internal sealed class JsonRpcConnection
{
    private readonly Stream _input;
    private readonly Stream _output;
    private readonly object _writeLock = new();
    private readonly byte[] _header = new byte[1];

    public static readonly JsonSerializerOptions Json = new() { WriteIndented = false, TypeInfoResolver = new System.Text.Json.Serialization.Metadata.DefaultJsonTypeInfoResolver() };

    public JsonRpcConnection(Stream input, Stream output)
    {
        _input = input;
        _output = output;
    }

    /// <summary>The next message, or null at the end of the input.</summary>
    public JsonObject? Read()
    {
        int contentLength = -1;
        var line = new StringBuilder();
        while (true)
        {
            // header lines, terminated by an empty line
            line.Clear();
            while (true)
            {
                int n = _input.Read(_header, 0, 1);
                if (n == 0) return null;
                char c = (char)_header[0];
                if (c == '\n') break;
                if (c != '\r') line.Append(c);
            }
            if (line.Length == 0)
            {
                if (contentLength >= 0) break;
                continue;  // stray empty line before the headers
            }
            string text = line.ToString();
            int colon = text.IndexOf(':');
            if (colon > 0 && text[..colon].Trim().Equals("Content-Length", StringComparison.OrdinalIgnoreCase))
                contentLength = int.Parse(text[(colon + 1)..].Trim());
        }

        var body = new byte[contentLength];
        int read = 0;
        while (read < contentLength)
        {
            int n = _input.Read(body, read, contentLength - read);
            if (n == 0) return null;
            read += n;
        }
        try
        {
            return JsonNode.Parse(body) as JsonObject;
        }
        catch (JsonException)
        {
            Send(new JsonObject { ["jsonrpc"] = "2.0", ["id"] = null, ["error"] = Error(RpcException.ParseError, "invalid JSON") });
            return new JsonObject();  // skipped by the caller (no method, no id)
        }
    }

    public void Send(JsonObject message)
    {
        byte[] body = Encoding.UTF8.GetBytes(message.ToJsonString(Json));
        byte[] header = Encoding.ASCII.GetBytes($"Content-Length: {body.Length}\r\n\r\n");
        lock (_writeLock)
        {
            _output.Write(header);
            _output.Write(body);
            _output.Flush();
        }
    }

    public void Respond(JsonNode? id, JsonNode? result) =>
        Send(new JsonObject { ["jsonrpc"] = "2.0", ["id"] = id?.DeepClone(), ["result"] = result });

    public void RespondError(JsonNode? id, int code, string message) =>
        Send(new JsonObject { ["jsonrpc"] = "2.0", ["id"] = id?.DeepClone(), ["error"] = Error(code, message) });

    public void Notify(string method, JsonNode? @params) =>
        Send(new JsonObject { ["jsonrpc"] = "2.0", ["method"] = method, ["params"] = @params });

    private static JsonObject Error(int code, string message) => new() { ["code"] = code, ["message"] = message };
}
