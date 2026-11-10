using System.Text.Json.Nodes;
using Microsoft.CodeAnalysis;
using Microsoft.CodeAnalysis.Text;

namespace MultiEngine.Tools.Lsp;

/// <summary>
/// LSP positions (line + character) to Roslyn offsets and back. The character unit is negotiated
/// at initialize: UTF-16 code units (the LSP default, what VS Code uses) or UTF-8 bytes (what the
/// engine's editor uses, as it stores text as UTF-8).
/// </summary>
internal sealed class Positions
{
    public bool Utf8 { get; set; }

    public int ToOffset(SourceText text, JsonNode? position)
    {
        if (position is null) throw new RpcException(RpcException.InvalidParams, "missing position");
        int line = (int)position["line"]!;
        int character = (int)position["character"]!;
        return ToOffset(text, line, character);
    }

    public int ToOffset(SourceText text, int line, int character)
    {
        if (line < 0) return 0;
        if (line >= text.Lines.Count) return text.Length;
        TextLine l = text.Lines[line];
        if (!Utf8) return Math.Min(l.Start + Math.Max(character, 0), l.End);
        // walk the line counting UTF-8 bytes
        int bytes = 0;
        int i = l.Start;
        while (i < l.End && bytes < character)
        {
            char c = text[i];
            if (char.IsHighSurrogate(c) && i + 1 < l.End && char.IsLowSurrogate(text[i + 1]))
            {
                bytes += 4;
                i += 2;
                continue;
            }
            bytes += c < 0x80 ? 1 : c < 0x800 ? 2 : 3;
            i++;
        }
        return i;
    }

    public JsonObject ToPosition(SourceText text, int offset)
    {
        offset = Math.Clamp(offset, 0, text.Length);
        LinePosition lp = text.Lines.GetLinePosition(offset);
        int character = lp.Character;
        if (Utf8)
        {
            TextLine l = text.Lines[lp.Line];
            int bytes = 0;
            for (int i = l.Start; i < offset; i++)
            {
                char c = text[i];
                if (char.IsHighSurrogate(c) && i + 1 < offset && char.IsLowSurrogate(text[i + 1]))
                {
                    bytes += 4;
                    i++;
                    continue;
                }
                bytes += c < 0x80 ? 1 : c < 0x800 ? 2 : 3;
            }
            character = bytes;
        }
        return new JsonObject { ["line"] = lp.Line, ["character"] = character };
    }

    public JsonObject ToRange(SourceText text, TextSpan span) =>
        new() { ["start"] = ToPosition(text, span.Start), ["end"] = ToPosition(text, span.End) };

    public TextSpan ToSpan(SourceText text, JsonNode? range)
    {
        if (range is null) throw new RpcException(RpcException.InvalidParams, "missing range");
        int start = ToOffset(text, range["start"]);
        int end = ToOffset(text, range["end"]);
        return TextSpan.FromBounds(start, Math.Max(start, end));
    }

    public JsonObject ToTextEdit(SourceText text, TextChange change) =>
        new() { ["range"] = ToRange(text, change.Span), ["newText"] = change.NewText ?? "" };

    /// <summary>A location in a file that may not be open (its text is read from the syntax tree).</summary>
    public JsonObject ToLocation(Location location)
    {
        var tree = location.SourceTree!;
        var text = tree.GetText();
        return new JsonObject { ["uri"] = Uris.FromPath(tree.FilePath), ["range"] = ToRange(text, location.SourceSpan) };
    }
}

internal static class Uris
{
    public static string FromPath(string path) => new Uri(Path.GetFullPath(path)).AbsoluteUri;

    /// <summary>A file:// URI or a plain path (the editor's AI tools send absolute paths).</summary>
    public static string ToPathOrPath(string uriOrPath) =>
        uriOrPath.StartsWith("file:", StringComparison.OrdinalIgnoreCase) ? ToPath(uriOrPath) : Path.GetFullPath(uriOrPath);

    public static string ToPath(string uri)
    {
        if (!uri.StartsWith("file:", StringComparison.OrdinalIgnoreCase)) return uri;
        return Path.GetFullPath(new Uri(uri).LocalPath);
    }
}
