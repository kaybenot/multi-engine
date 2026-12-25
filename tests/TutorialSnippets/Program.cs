// The tutorials' C# and the C# of package samples, compiled as game projects (see TutorialSnippets.csproj).
using System.Diagnostics;
using System.Text.Json.Nodes;
using System.Text.RegularExpressions;

string engine = Path.GetFullPath(args.Length > 0 ? args[0] : Directory.GetCurrentDirectory());
string tools = Path.Combine(engine, "bin", "tools", "Engine.Tools.dll");
if (!File.Exists(tools))
{
    Console.Error.WriteLine($"tutorial snippets: {tools} is missing (build the engine first)");
    return 2;
}

int failures = 0;
foreach (string tutorials in Directory.GetDirectories(Path.Combine(engine, "docs", "tutorials")).Order())
{
    string language = Path.GetFileName(tutorials);
    string project = NewProject(language);

    // every complete file: [Component]s, messages and events to Shared, systems to their side. A page
    // that shows a class again (grown by new code) replaces the earlier version, like the reader does.
    int files = 0;
    var byType = new Dictionary<string, string>();
    foreach (string page in Directory.EnumerateFiles(tutorials, "*.md").Order())
    {
        int n = 0;
        foreach (Match m in Regex.Matches(File.ReadAllText(page).Replace("\r\n", "\n"), "```csharp\n(.*?)```", RegexOptions.Singleline))
        {
            string code = m.Groups[1].Value;
            ++n;
            if (!Regex.IsMatch(code, @"^namespace\s", RegexOptions.Multiline)) continue;  // an illustration, not a file
            string area = Regex.IsMatch(code, @":\s*(ServerSystem|GlobalSystem)\b") ? "Server"
                        : Regex.IsMatch(code, @":\s*ClientSystem\b") ? "Client" : "Shared";
            string type = Regex.Match(code, @"\b(?:class|struct|record)\s+(\w+)").Groups[1].Value;
            string file = Path.Combine(project, "Scripts", area, $"Tutorial_{Path.GetFileNameWithoutExtension(page)}_{n}.cs");
            if (byType.TryGetValue(type, out var earlier)) File.Delete(earlier);
            else ++files;
            byType[type] = file;
            File.WriteAllText(file, code);
        }
    }
    if (!Lint(project, $"tutorials ({language}): {files} files compiled as a game project")) ++failures;
}

// The C# of package samples (packages/<id>/Samples~/<sample>/Scripts) that need nothing but the engine's
// C#: copied into a game project as the Package Manager imports them.
foreach (string package in new[] { "me.netcode", "me.physics", "me.render.universal", "me.navigation", "me.interactions", "me.audio", "me.softbody", "me.terrain.graph", "me.vegetation" })
{
    string project = NewProject("samples-" + package);
    int files = 0;
    foreach (string sample in Directory.GetDirectories(Path.Combine(engine, "packages", package, "Samples~")).Order())
    {
        string scripts = Path.Combine(sample, "Scripts");
        if (!Directory.Exists(scripts)) continue;
        foreach (string cs in Directory.EnumerateFiles(scripts, "*.cs", SearchOption.AllDirectories))
        {
            string target = Path.Combine(project, "Scripts", Path.GetRelativePath(scripts, cs));
            Directory.CreateDirectory(Path.GetDirectoryName(target)!);
            File.Copy(cs, Path.Combine(Path.GetDirectoryName(target)!, Path.GetFileName(sample) + "_" + Path.GetFileName(cs)));
            ++files;
        }
    }
    if (!Lint(project, $"samples of {package}: {files} files compiled as a game project")) ++failures;
}
// Deep profiling (DeepProfile.targets): the same samples rewritten with a zone in every method still compile
// (the rewritten copies replace the scripts, as the build target does).
{
    string project = NewProject("deep-profiling");
    int files = 0;
    foreach (string package in new[] { "me.netcode", "me.physics", "me.render.universal", "me.navigation" })
        foreach (string sample in Directory.GetDirectories(Path.Combine(engine, "packages", package, "Samples~")).Order())
        {
            string scripts = Path.Combine(sample, "Scripts");
            if (!Directory.Exists(scripts)) continue;
            foreach (string cs in Directory.EnumerateFiles(scripts, "*.cs", SearchOption.AllDirectories))
            {
                string target = Path.Combine(project, "Scripts", Path.GetRelativePath(scripts, cs));
                Directory.CreateDirectory(Path.GetDirectoryName(target)!);
                File.Copy(cs, Path.Combine(Path.GetDirectoryName(target)!, package + "_" + Path.GetFileName(sample) + "_" + Path.GetFileName(cs)));
            }
        }
    bool ok = true;
    foreach (string area in new[] { "Shared", "Server", "Client" })
    {
        string dir = Path.Combine(project, "Scripts", area);
        var sources = Directory.EnumerateFiles(dir, "*.cs", SearchOption.AllDirectories).ToList();
        string list = Path.Combine(project, area + ".deep.files"), output = Path.Combine(project, "deep-" + area);
        File.WriteAllLines(list, sources);
        var run = Process.Start(new ProcessStartInfo("dotnet", $"\"{tools}\" instrument \"{list}\" \"{output}\" Game.{area}") { RedirectStandardOutput = true })!;
        string said = run.StandardOutput.ReadToEnd();
        run.WaitForExit();
        ok &= run.ExitCode == 0 && said.Contains("deep profiling:");
        foreach (string cs in sources) File.Delete(cs);
        foreach (string cs in Directory.EnumerateFiles(output, "*.cs"))
        {
            File.Copy(cs, Path.Combine(dir, "Deep_" + Path.GetFileName(cs)));
            ++files;
        }
    }
    if (!ok) Console.WriteLine("  FAIL Engine.Tools instrument");
    if (!ok || !Lint(project, $"deep profiling: {files} instrumented files compiled as a game project")) ++failures;
}
// The linter's hint ME110: exactly the lines that say so (a value that changes often and is sent in full), as information,
// so that it never fails a build.
{
    string project = NewProject("rules");
    string file = Path.Combine(project, "Scripts", "Shared", "Rules.cs");
    File.WriteAllText(file, """
        using System.Numerics;
        using MultiEngine;
        namespace Game;
        [Component]
        public partial struct Hints : IComponent
        {
            [Sync] public float Charge;                                        // ME110
            [Sync(SyncMode.Unreliable)] public Vector3 Velocity;               // ME110
            [Sync] public WorldPosition Goal;                                  // ME110
            [Sync, Quantize(0f, 1f, 8)] public float Small;
            [Sync, Angle] public float Heading;
            [Sync(SyncMode.Reliable)] public float Rare;
            [Sync(SyncMode.OwnerOnly)] public Vector3 Own;
            [Sync] public Quaternion Rotation;
            [Sync] public int Number;
            public float ServerOnly;
        #pragma warning disable ME110
            [Sync] public float Exact;
        #pragma warning restore ME110
        }
        [Component, Predicted]
        public partial struct Computed : IComponent { [Sync] public float Value; }
        """);
    var expected = File.ReadAllLines(file).Select((line, i) => (line, i)).Where(l => l.line.EndsWith("// ME110")).Select(l => l.i + 1).ToList();
    bool ok = LintOutput(project, "rules: a hint for floats sent in full (ME110)", out string said);
    var found = Regex.Matches(said, @"Rules\.cs\((\d+),\d+\): info ME110").Select(m => int.Parse(m.Groups[1].Value)).ToList();
    if (ok && !found.SequenceEqual(expected))
    {
        Console.WriteLine($"  FAIL ME110 on lines {string.Join(", ", found)}, expected {string.Join(", ", expected)}\n{said}");
        ok = false;
    }
    if (!ok) ++failures;
}
Console.WriteLine($"tutorial snippets: {(failures == 0 ? "ok" : failures + " project(s) failed")}");
return failures == 0 ? 0 : 1;

// A game project from the template, as "New project" makes it, in a temporary folder.
string NewProject(string name)
{
    string project = Path.Combine(Path.GetTempPath(), "me_tutorial_snippets", name);
    if (Directory.Exists(project)) Directory.Delete(project, true);
    CopyFolder(Path.Combine(engine, "templates", "project"), project);
    foreach (string cs in Directory.EnumerateFiles(Path.Combine(project, "Scripts"), "*.cs", SearchOption.AllDirectories))
        File.WriteAllText(cs, File.ReadAllText(cs).Replace("{{NAMESPACE}}", "Game"));  // what "New project" fills in

    // what the tutorials do in the editor before their code: the Interact action (05-coins)
    string inputFile = Path.Combine(project, "ProjectSettings", "Input.json");
    var input = JsonNode.Parse(File.ReadAllText(inputFile))!;
    var player = input["maps"]!.AsArray().First(m => (string?)m!["name"] == "Player")!;
    player["actions"]!.AsArray().Add(JsonNode.Parse("""{ "name": "Interact", "type": "button", "bindings": [ { "path": "Keyboard/E" } ] }"""));
    // 11-fast-interactions: network actions, action tags, interaction and projectile types
    player["actions"]!.AsArray().Add(JsonNode.Parse("""{ "name": "Attack", "type": "button", "network": true, "bindings": [ { "path": "Keyboard/Q" } ] }"""));
    player["actions"]!.AsArray().Add(JsonNode.Parse("""{ "name": "Guard", "type": "button", "network": true, "bindings": [ { "path": "Keyboard/F" } ] }"""));
    File.WriteAllText(Path.Combine(project, "ProjectSettings", "Actions.json"), """{ "tags": ["Attack", "Guard", "Cancel"] }""");
    File.WriteAllText(Path.Combine(project, "ProjectSettings", "Interactions.json"),
        """{ "types": [ { "name": "Slash", "policy": "TargetView", "compensationMs": 200 }, { "name": "Arrow", "policy": "TargetView", "compensationMs": 200 } ], "projectileTypes": ["Arrow"] }""");
    File.WriteAllText(inputFile, input.ToJsonString(new System.Text.Json.JsonSerializerOptions { WriteIndented = true }));

    // Library/Engine.props as the editor writes it: the packages' C# assemblies, and the files the
    // generator turns into InputActions / MapNames / PhysicsLayers
    Directory.CreateDirectory(Path.Combine(project, "Library"));
    var references = Directory.EnumerateFiles(Path.Combine(engine, "bin", "managed"), "MultiEngine.*.dll").Order()
        .Select(dll => $"    <Reference Include=\"{Path.GetFileNameWithoutExtension(dll)}\"><HintPath>{dll}</HintPath></Reference>");
    File.WriteAllText(Path.Combine(project, "Library", "Engine.props"),
        "<Project>\n  <ItemGroup>\n" + string.Join("\n", references) + "\n  </ItemGroup>\n" +
        "  <ItemGroup Condition=\"'$(MSBuildProjectName)' == 'Game.Shared'\">\n" +
        "    <AdditionalFiles Include=\"$(MSBuildThisFileDirectory)../ProjectSettings/Input.json\" />\n" +
        "    <AdditionalFiles Include=\"$(MSBuildThisFileDirectory)../ProjectSettings/Physics.json\" />\n" +
        "    <AdditionalFiles Include=\"$(MSBuildThisFileDirectory)../ProjectSettings/Actions.json\" />\n" +
        "    <AdditionalFiles Include=\"$(MSBuildThisFileDirectory)../ProjectSettings/Interactions.json\" />\n" +
        "    <AdditionalFiles Include=\"$(MSBuildThisFileDirectory)../Assets/**/*.map\" />\n" +
        "  </ItemGroup>\n</Project>\n");

    return project;
}

// Compiles the project with the engine's generator and analyzer (warnings are errors) and reports it.
bool Lint(string project, string what) => LintOutput(project, what, out _);
bool LintOutput(string project, string what, out string output)
{
    var lint = Process.Start(new ProcessStartInfo("dotnet", $"\"{tools}\" lint \"{project}\" --engine \"{engine}\" --warnaserror")
    {
        RedirectStandardOutput = true,
        RedirectStandardError = true,
    })!;
    output = lint.StandardOutput.ReadToEnd() + lint.StandardError.ReadToEnd();
    lint.WaitForExit();
    bool ok = lint.ExitCode == 0;
    Console.WriteLine($"  {(ok ? "ok  " : "FAIL")} {what}");
    if (!ok) Console.WriteLine(output);
    return ok;
}

static void CopyFolder(string from, string to)
{
    Directory.CreateDirectory(to);
    foreach (string file in Directory.EnumerateFiles(from)) File.Copy(file, Path.Combine(to, Path.GetFileName(file)));
    foreach (string dir in Directory.EnumerateDirectories(from)) CopyFolder(dir, Path.Combine(to, Path.GetFileName(dir)));
}
