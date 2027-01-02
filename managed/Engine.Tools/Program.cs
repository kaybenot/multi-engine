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

          Engine.Tools api <name or words> [--project <dir>] [--all] [--limit N]
              The engine's C# API from its documentation files, without the editor: a type by name with
              its members and examples, or every member matching the words. Only the packages the project
              uses (--all: every package, the others marked "(package X is disabled)").

          Engine.Tools api-overview [package | namespace] [--project <dir>] [--out <file>]
              One line per public type of the packages the project uses, by package and namespace. The
              editor writes it to Library/AI/api-overview.md.

          Engine.Tools docs list [--json]
          Engine.Tools docs read <id>
              The documentation as Markdown: tutorials, manual, packages' manuals, engine guide, README.

          Engine.Tools serve <Builds/Web/Game> [--port <n>] [--no-threads] [--open]
              A game's Web build on a web server that only this computer can reach, to try it (default port: the first
              free one from 8000). --open: opens the browser. It sends the headers browsers ask for before they allow
              threads; --no-threads leaves them out, as many web hosts do. Ctrl+C stops it.

          Engine.Tools mcp [--url <http://127.0.0.1:port/mcp>] [--project <folder>]
              MCP server on stdin/stdout for AI assistants that start servers as programs (Claude
              Desktop, Claude Code, ...): forwards everything to a running editor (Window > AI Assistants
              (MCP)): the one with --project open, else the user's (<user data>/MultiEngine/Editor/mcp.json),
              else the newest running one. Its tool editor_start starts an editor in the background (no
              window, no focus taken, no sound) when none runs, and connects to it.

          Engine.Tools editor start --project <folder> [--visible] [--config debug|release] [--user-dir <dir>] [--timeout <s>] [--quit-after <min>[:<min>]]
          Engine.Tools editor list
          Engine.Tools editor show [--project <folder>]
          Engine.Tools editor quit [--project <folder>] [--discard] [--user-asked]
              start: an editor with the project, in the background (--visible: with its window), waiting
              until its MCP server is up; prints its pid, MCP address, build (Debug / Release) and settings
              folder as JSON. From a source checkout it is the Release editor when that is built (--config or
              the ME_EDITOR_CONFIG variable picks one). An editor that already has the project open is reused. In the
              background it closes itself after 10 min without tool calls, or 3 min after the last client disconnected
              (Window > AI Assistants; --quit-after 60:5 for this one, 0: never). list: the running editors as JSON. show: an editor
              in the background (the one with --project) comes onto the screen and to the front - the user takes
              it over. quit: it closes (unsaved changes saved, --discard: dropped);
              an editor on the user's screen only with --user-asked.

        <dir> of the engine defaults to the folder this tool was built into (bin/tools -> engine root); api, api-overview
        and docs take it from the project (Library/Engine.props, written by the editor) when there is one. The project is
        --project or the current folder when it is a game project.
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
                    return await new StdioBridge(protocolOut, Option("--url"), Option("--project"), engineDir).RunAsync(Console.OpenStandardInput());
                }
                case "editor":
                    return await EditorInstances.CommandAsync(args, Option, engineDir);
                case "api":
                    return AiCommands.Api(args, Option);
                case "api-overview":
                    return AiCommands.ApiOverview(args, Option);
                case "docs" when args.Length > 1 && args[1] is "list" or "read":
                    return AiCommands.Docs(args, Option);
                case "docs":
                {
                    string output = Path.GetFullPath(Option("--out") ?? Path.Combine(engineDir, "bin", "docs"));
                    var generator = new DocGenerator(engineDir, output);
                    int pages = generator.Generate();
                    Console.WriteLine($"Documentation: {pages} pages -> {Path.Combine(output, "index.html")}");
                    return 0;
                }
                case "instrument" when args.Length >= 4:  // deep profiling (DeepProfile.targets)
                    return DeepProfile.Run(args[1], args[2], args[3]);
                case "serve":
                {
                    if (args.Length < 2 || args[1].StartsWith("--"))
                    {
                        Console.Error.WriteLine("serve: give the folder of a Web build (Builds/Web/<Game>).");
                        return 2;
                    }
                    int? port = null;
                    if (Option("--port") is { } text)
                    {
                        if (!int.TryParse(text, out int number) || number is < 1 or > 65535)
                        {
                            Console.Error.WriteLine($"serve: --port {text}: not a port");
                            return 2;
                        }
                        port = number;
                    }
                    return await WebServe.RunAsync(args[1], port, !args.Contains("--no-threads"), args.Contains("--open"));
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
