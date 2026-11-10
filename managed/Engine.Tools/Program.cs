using System.Text;
using MultiEngine.Tools.Docs;
using MultiEngine.Tools.Lsp;
using MultiEngine.Tools.Mcp;
using MultiEngine.Tools.Workspace;

namespace MultiEngine.Tools;

internal static class Program
{
    private const string Usage = """
        Multi Engine tools

          Engine.Tools lsp [--engine <dir>]
              C# language server on stdin/stdout (Language Server Protocol). The editor starts it
              for the open project; any LSP client can use it (rootUri = the game project folder).

          Engine.Tools docs [--engine <dir>] [--out <dir>]
              Writes the documentation site: API reference of Engine.Managed (from its ///
              comments), the manual (docs/manual/<language>/*.md) and the analyzer rules.
              Default output: <engine>/bin/docs

          Engine.Tools lint <project folder> [--engine <dir>] [--warnaserror]
              Prints compiler and analyzer diagnostics of the game's scripts. Exit code 1 when
              there are errors (or warnings with --warnaserror).

          Engine.Tools mcp [--url <http://127.0.0.1:port/mcp>]
              MCP server on stdin/stdout for AI assistants that start servers as programs (Claude
              Desktop, ...): forwards everything to the running editor (Window > AI Assistants (MCP)),
              which it finds through <user data>/MultiEngine/Editor/mcp.json.

        <dir> of the engine defaults to the folder this tool was built into (bin/tools -> engine root).
        """;

    private static async Task<int> Main(string[] args)
    {
        if (args.Length == 0 || args[0] is "-h" or "--help" or "help")
        {
            Console.WriteLine(Usage);
            return args.Length == 0 ? 2 : 0;
        }

        string? Option(string name)
        {
            int i = Array.IndexOf(args, name);
            return i >= 0 && i + 1 < args.Length ? args[i + 1] : null;
        }
        string engineDir = Path.GetFullPath(Option("--engine") ?? EngineLocator.DefaultEngineDir());

        try
        {
            switch (args[0])
            {
                case "lsp":
                {
                    // stdout belongs to the protocol: anything printed by mistake would break it.
                    var protocolOut = Console.OpenStandardOutput();
                    Console.SetOut(new StreamWriter(Console.OpenStandardError(), new UTF8Encoding(false)) { AutoFlush = true });
                    var server = new LanguageServer(Console.OpenStandardInput(), protocolOut, engineDir);
                    return await server.RunAsync();
                }
                case "mcp":
                {
                    var protocolOut = Console.OpenStandardOutput();
                    Console.SetOut(new StreamWriter(Console.OpenStandardError(), new UTF8Encoding(false)) { AutoFlush = true });
                    return await new StdioBridge(protocolOut, Option("--url")).RunAsync(Console.OpenStandardInput());
                }
                case "docs":
                {
                    string output = Path.GetFullPath(Option("--out") ?? Path.Combine(engineDir, "bin", "docs"));
                    var generator = new DocGenerator(engineDir, output);
                    int pages = generator.Generate();
                    Console.WriteLine($"Documentation: {pages} pages -> {Path.Combine(output, "index.html")}");
                    return 0;
                }
                case "lint":
                {
                    if (args.Length < 2 || args[1].StartsWith("--"))
                    {
                        Console.Error.WriteLine("lint: missing project folder");
                        return 2;
                    }
                    return await Linter.RunAsync(Path.GetFullPath(args[1]), engineDir, args.Contains("--warnaserror"));
                }
                default:
                    Console.Error.WriteLine($"Unknown command '{args[0]}'.\n");
                    Console.Error.WriteLine(Usage);
                    return 2;
            }
        }
        catch (Exception ex)
        {
            Console.Error.WriteLine($"error: {ex}");
            return 1;
        }
    }
}
