using System.IO.Pipes;
using System.Net.Sockets;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.Json.Nodes;
using MultiEngine.Authentication;
using MultiEngine.Discord;
using MultiEngine.Runtime;
using MultiEngine.Social;
using MultiEngine.Steamworks;

namespace MultiEngine.Tests;

// Packages me.social, me.discord and me.steam without Steam and Discord: which address friends get, joining, Discord's
// protocol against a stand-in of the app on a real socket, Steam's messages. With ME_TEST_FAKE_STEAM (the stand-in of Steam's
// library that CMake builds, set by ctest) also the calls into the package's native part.
internal static partial class Program
{
    /// <summary>What the hub showed a platform.</summary>
    private sealed class RecordingPlatform : SocialPlatform
    {
        public static RecordingPlatform? Last;
        public RecordingPlatform() => Last = this;
        public int Starts, Changes, Flushes, Stops, Invites;
        public SocialStatus? Status;
        public bool Fails;
        public override string Id => "test";
        public override void Start() => Starts++;
        public override void Update(SocialStatus? status, bool changed)
        {
            if (Fails) throw new InvalidOperationException("the platform broke");
            Status = status;
            if (changed) Changes++;
        }
        public override void Flush() => Flushes++;
        public override void Stop() => Stops++;
        public override bool CanInvite => true;
        public override bool Invite() { Invites++; return true; }
        public static void Asked(JoinAsk ask) => Ask(ask);
    }

    private static void SocialAddresses()
    {
        string? Pick(SessionView view, out string? problem, bool ip = false, string? chosen = null, bool allowed = true) =>
            JoinAddress.Pick(view, chosen, allowed, ip, out problem);
        var host = new SessionView { Mode = SessionMode.Local, Open = true, PlatformAddress = "steam:42", JoinCode = "K7QM2X", PublicAddress = "203.0.113.5:7777" };
        Check(Pick(host, out var problem) == "steam:42" && problem is null, "Steam's address first");
        Check(Pick(host with { PlatformAddress = null }, out _) == "code:K7QM2X", "then the join code");
        var plain = host with { PlatformAddress = null, JoinCode = null };
        Check(Pick(plain, out problem) is null && problem!.Contains("Share IP"), "the host's IP address is not given away");
        Check(Pick(plain, out problem, ip: true) == "203.0.113.5:7777" && problem is null, "...unless the project says so");
        Check(Pick(plain with { PublicAddress = null }, out problem, ip: true) is null && problem!.Contains("no address"), "nothing known yet");
        Check(Pick(host with { Open = false }, out problem) is null && problem!.Contains("OpenToNetwork"), "a game that is not open");
        Check(Pick(host, out problem, allowed: false) is null && problem!.Contains("Allowed"), "the game does not want friends now");
        Check(Pick(host, out _, chosen: "lobby.example.com:9000") == "lobby.example.com:9000", "the game's own address wins");
        Check(Pick(host, out problem, chosen: "not an address") is null && problem is not null, "...if it is one");
        Check(Pick(new SessionView(), out problem) is null && problem!.Contains("no game"), "in the menu");

        SessionView At(string address) => new() { Mode = SessionMode.Remote, Address = address };
        foreach (string shared in new[] { "play.example.com:7777", "play.example.com", "wss://play.example.com/game", "steam:76561197960287930", "code:K7QM2X", "play.example.com:7777#" + new string('a', 64) })
            Check(Pick(At(shared), out _) == shared, $"on a server: {shared}");
        foreach (string numeric in new[] { "192.168.1.5:7777", "[2001:db8::5]:7777", "2001:db8::5", "ws://203.0.113.5:7778/" })
        {
            Check(Pick(At(numeric), out problem) is null && problem!.Contains("numeric"), $"a numeric address stays private: {numeric}");
            Check(Pick(At(numeric), out _, ip: true) == numeric, $"...shared when asked: {numeric}");
        }
        foreach (string here in new[] { "127.0.0.1:7777", "localhost:7777", "[::1]:7777", "ws://localhost:7778/" })
            Check(Pick(At(here), out problem, ip: true) is null && problem!.Contains("this computer"), $"this computer is never shared: {here}");

        foreach (string bad in new[] { "", "-rhi=webgpu", "a b", "a\nb", "host\"", "host;rm", "ż.pl", new string('a', 257) }) Check(!JoinAddress.IsValid(bad), $"not an address: {bad}");
        Check(JoinAddress.PartyId("steam:42") == JoinAddress.PartyId("steam:42") && JoinAddress.PartyId("steam:42") != JoinAddress.PartyId("steam:43")
              && !JoinAddress.PartyId("steam:42").Contains("42:") && JoinAddress.PartyId("steam:42").Length == 32, "party ids");
    }

    private static void SocialJoining()
    {
        var hub = SocialHub.Instance;
        hub.Reset();
        try
        {
            hub.SetPlatforms([typeof(SocialPlatform), typeof(RecordingPlatform), typeof(string)]);
            var platform = RecordingPlatform.Last!;
            var settings = new SocialSettings { MaxFriends = 3 };
            var menu = new SessionView();
            hub.ClientStarted();
            Check(platform.Starts == 1 && hub.Platforms.Count == 1, "the platforms start with the client");

            // the status: once per change, the party from the game or from the engine
            hub.Update(menu, settings, 0);
            hub.Update(menu, settings, 0.1);
            Check(platform.Changes == 1 && platform.Status is { JoinAddress: null, PartyId: null, PartySize: 0 }, "a game that sets nothing");
            Presence.Set(new PresenceInfo { Details = "In a mine" });
            hub.Update(menu, settings, 0.2);
            Presence.Set(new PresenceInfo { Details = "In a mine" });
            hub.Update(menu, settings, 0.3);
            Check(platform.Changes == 2 && platform.Status!.Info.Details == "In a mine", "the same status again is no change");
            var open = new SessionView { Mode = SessionMode.Local, Open = true, PlatformAddress = "steam:42", NetworkPlayers = 1 };
            hub.Update(open, settings, 0.4);
            Check(platform.Status is { JoinAddress: "steam:42", PartySize: 2, PartyMax: 4, PartyId.Length: 32 } && Joining.SharedAddress == "steam:42" && Joining.Problem is null, "a game open to friends");
            hub.Update(open, settings with { MaxFriends = 0 }, 0.4);
            Check(platform.Status is { PartySize: 2, PartyMax: 0 }, "no limit of friends");
            Presence.Set(new PresenceInfo { PartySize = 5, PartyMax = 8 });
            hub.Update(open, settings, 0.5);
            Check(platform.Status is { PartySize: 5, PartyMax: 8 }, "the game's own party");
            Check(Joining.CanInvite && Joining.Invite() && platform.Invites == 1, "the platform's window for invitations");
            Presence.Enabled = false;
            hub.Update(open, settings, 0.6);
            Check(platform.Status is null && !Joining.CanInvite && !Joining.Invite() && Joining.SharedAddress is null, "the player turned it off");
            Presence.Enabled = true;

            // a friend's game: announced, joined in the next frame
            Joining.Raise(new JoinRequest { Address = "steam:77", Platform = "test", FriendName = "Zoë" });
            var frame = hub.Update(menu, settings, 1);
            Check(frame is { JoinRequested: true, Connect: null } && Joining.Request?.FriendName == "Zoë", "the game hears of it first");
            frame = hub.Update(menu, settings, 1.1);
            Check(frame is { JoinRequested: false, Connect: "steam:77" } && Joining.Request is null, "then the player joins");
            Check(hub.Update(menu, settings, 1.2).Connect is null, "...once");
            // held, and answered later; a new client hears of it again
            Joining.Raise(new JoinRequest { Address = "steam:77" });
            hub.Update(menu, settings, 2);
            Joining.Request!.Hold();
            for (int i = 0; i < 5; i++) Check(hub.Update(menu, settings, 2.1).Connect is null, "held");
            hub.ClientStopped();
            hub.ClientStarted();
            Check(hub.Update(menu, settings, 2.2).JoinRequested, "the next client hears of it");
            Joining.Request!.Accept();
            Joining.Request!.Dismiss();  // too late
            Check(hub.Update(menu, settings, 2.3).Connect == "steam:77", "accepted");
            Joining.Raise(new JoinRequest { Address = "steam:77" });
            hub.Update(menu, settings, 3);
            Joining.Request!.Dismiss();
            Check(hub.Update(menu, settings, 3.1).Connect is null && Joining.Request is null, "dismissed");
            Joining.Raise(new JoinRequest { Address = "steam:77" });
            var asking = settings with { JoinAutomatically = false };
            hub.Update(menu, asking, 4);
            Check(hub.Update(menu, asking, 4.1).Connect is null && Joining.Request is not null, "without joining automatically it waits");
            Joining.Raise(new JoinRequest { Address = "steam:78" });
            Check(hub.Update(menu, asking, 4.2).JoinRequested && Joining.Request!.Address == "steam:78", "the newest wins");
            Joining.Request!.Accept();
            Check(hub.Update(menu, asking, 4.3).Connect == "steam:78", "...and is joined");
            // already there; not an address
            Joining.Raise(new JoinRequest { Address = "steam:42" });
            hub.Update(open, settings, 5);
            Check(hub.Update(open, settings, 5.1).Connect is null && Joining.Request is null, "the player's own game");
            Joining.Raise(new JoinRequest { Address = "a b --rhi=webgpu" });
            Check(Joining.Request is null, "what is no address is ignored");

            // friends who ask
            bool? answer = null;
            RecordingPlatform.Asked(new JoinAsk("test", "1", "Ola", yes => answer = yes));
            RecordingPlatform.Asked(new JoinAsk("test", "2", "Jan", _ => { }));
            Check(hub.Update(open, settings, 10).JoinAsked == 2 && Joining.Asks.Count == 2, "two friends ask");
            Joining.Asks[0].Accept();
            Joining.Asks[0].Reject();
            Check(answer == true && hub.Update(open, settings, 11) is { JoinAsked: 0 } && Joining.Asks.Count == 1, "answered once");
            hub.Update(open, settings, 41);
            Check(Joining.Asks.Count == 0, "nobody answered: gone after a while");

            // a platform that breaks is left out, the game goes on
            platform.Fails = true;
            hub.Update(open, settings, 42);
            Check(hub.Platforms.Count == 0, "a broken platform is left out");
        }
        finally { hub.Reset(); }
    }

    // ------------------------------------------------------------------ Discord

    /// <summary>The Discord app as its documentation describes it: a socket that takes frames of an opcode, a length and JSON.</summary>
    private sealed class FakeDiscord : IDisposable
    {
        private readonly Socket _listener = new(AddressFamily.Unix, SocketType.Stream, ProtocolType.Unspecified);
        private readonly string _path = Path.Combine(Path.GetTempPath(), $"me-discord-{Environment.ProcessId}-{Guid.NewGuid():N}"[..40]);
        private readonly SemaphoreSlim _writing = new(1, 1);
        public Stream? Player;

        public FakeDiscord()
        {
            _listener.Bind(new UnixDomainSocketEndPoint(_path));
            _listener.Listen();
        }

        /// <summary>What the game opens; null while "Discord does not run".</summary>
        public async Task<Stream?> Open(CancellationToken cancel)
        {
            var socket = new Socket(AddressFamily.Unix, SocketType.Stream, ProtocolType.Unspecified);
            await socket.ConnectAsync(new UnixDomainSocketEndPoint(_path), cancel);
            return new NetworkStream(socket, true);
        }

        public async Task Accept() => Player = new NetworkStream(await _listener.AcceptAsync().WaitAsync(Patience), true);
        public async Task<(DiscordConnection.Opcode Opcode, JsonObject? Json)> Read()
        {
            using var timeout = new CancellationTokenSource(Patience);
            return await DiscordConnection.ReadAsync(Player!, timeout.Token);
        }
        public Task Write(DiscordConnection.Opcode opcode, string json) =>
            DiscordConnection.WriteAsync(Player!, _writing, opcode, (JsonObject)JsonNode.Parse(json)!, default);

        /// <summary>The handshake and the two subscriptions.</summary>
        public async Task Greet()
        {
            await Accept();
            var (opcode, hello) = await Read();
            Check(opcode == DiscordConnection.Opcode.Handshake && (int?)hello?["v"] == 1 && (string?)hello["client_id"] == "123456", "discord: the handshake");
            await Write(DiscordConnection.Opcode.Frame,
                        """{"cmd":"DISPATCH","evt":"READY","data":{"v":1,"user":{"id":"53908232506183680","username":"mason","global_name":"Mason","avatar":"a1b2"}}}""");
            var wanted = new HashSet<string> { "ACTIVITY_JOIN", "ACTIVITY_JOIN_REQUEST" };
            for (int i = 0; i < 2; i++)
            {
                var (_, subscribe) = await Read();
                Check((string?)subscribe?["cmd"] == "SUBSCRIBE" && wanted.Remove((string)subscribe["evt"]!) && subscribe["nonce"] is not null, "discord: subscribes");
            }
        }

        public void Dispose()
        {
            Player?.Dispose();
            _listener.Dispose();
            File.Delete(_path);
        }
    }

    private static readonly TimeSpan Patience = TimeSpan.FromSeconds(20);

    private static async Task Until(Func<bool> done, string what)
    {
        var deadline = DateTime.UtcNow + Patience;
        while (!done() && DateTime.UtcNow < deadline) await Task.Delay(5);
        Check(done(), what);
    }

    private static void DiscordActivities()
    {
        var settings = new DiscordSettings
        {
            Image = "cover", ImageText = "The game",
            Buttons = [new DiscordButton { Label = "Website", Url = "https://example.com" }, new DiscordButton { Label = "Bad", Url = "file:///etc/passwd" }],
        };
        var started = DateTimeOffset.FromUnixTimeSeconds(1700000000);
        var plain = DiscordActivity.Build(new SocialStatus { Started = started, Info = new PresenceInfo { Details = "x", State = new string('ż', 200) } }, settings, out var problem);
        Check(problem is null && (long?)plain["timestamps"]?["start"] == 1700000000 && (string?)plain["assets"]?["large_image"] == "cover"
              && (string?)plain["assets"]?["large_text"] == "The game", "discord: time and picture");
        Check(((string)plain["details"]!).Length == 2 && ((string)plain["state"]!).Length == 128, "discord: texts between 2 and 128 characters");
        Check(plain["party"] is null && plain["secrets"] is null && plain["buttons"] is JsonArray { Count: 1 }, "discord: links while nobody can join, only web addresses");

        var party = new SocialStatus { Started = started, JoinAddress = "steam:42", PartyId = JoinAddress.PartyId("steam:42"), PartySize = 2, PartyMax = 4 };
        var open = DiscordActivity.Build(party, settings, out problem);
        Check((string?)open["secrets"]?["join"] == "steam:42" && open["buttons"] is null && (string?)open["party"]?["id"] == party.PartyId
              && open["party"]?["size"]?.ToJsonString() == "[2,4]", "discord: a Join button");
        Check(DiscordActivity.Build(party with { PartySize = 0, PartyMax = 0 }, settings, out _)["party"]?["size"]?.ToJsonString() == "[1,2]", "discord: a party of unknown size has room");
        Check(DiscordActivity.Build(party with { PartySize = 4, PartyMax = 4 }, settings, out _)["party"]?["size"]?.ToJsonString() == "[4,4]", "discord: a full party");
        var longAddress = DiscordActivity.Build(party with { JoinAddress = new string('a', 129) }, settings, out problem);
        Check(problem is not null && longAddress["secrets"] is null && longAddress["party"]?["id"] is null, "discord: an address too long for Discord");
        var round = DiscordActivity.Build(new SocialStatus { Started = started, Info = new PresenceInfo { Until = started.AddMinutes(5), Image = "mine", SmallImage = "knight", SmallImageText = "Knight" } }, settings, out _);
        Check((long?)round["timestamps"]?["end"] == 1700000300 && round["timestamps"]?["start"] is null && (string?)round["assets"]?["large_image"] == "mine"
              && round["assets"]?["large_text"] is null && (string?)round["assets"]?["small_image"] == "knight", "discord: the end of a round, the game's own pictures");
        Check(DiscordActivity.Build(new SocialStatus { Info = new PresenceInfo { ShowTime = false } }, new DiscordSettings(), out _) is var bare
              && bare["timestamps"] is null && bare["assets"] is null, "discord: nothing that is not set");
        Check(new DiscordSettings { ApplicationId = "1234567890" }.HasApplication && !new DiscordSettings { ApplicationId = "my game" }.HasApplication, "discord: an application id is a number");

        // where the pipe is
        var paths = DiscordConnection.SocketPaths(name => name == "XDG_RUNTIME_DIR" ? "/run/user/1000" : name == "TMPDIR" ? "/other" : null).ToList();
        Check(paths[0].Replace('\\', '/') == "/run/user/1000/discord-ipc-0" && paths.Count == 30 && paths.Any(p => p.Contains("com.discordapp.Discord")) && paths.Any(p => p.Contains("snap.discord")), "discord: its folders");
        Check(DiscordConnection.SocketPaths(_ => null).First().Replace('\\', '/') == "/tmp/discord-ipc-0", "discord: /tmp when nothing is set");

        // starting the game from Discord
        string folder = Path.Combine(Path.GetTempPath(), $"me-discord-apps-{Environment.ProcessId}");
        try
        {
            Check(DiscordLaunch.WriteDesktopFile(folder, "123456", "My\nGame", "/games/50% $off/game", null), "discord: a .desktop file");
            string text = File.ReadAllText(Path.Combine(folder, "discord-123456.desktop"));
            Check(text.Contains("MimeType=x-scheme-handler/discord-123456;") && text.Contains("Name=MyGame\n") && text.Contains("Exec=\"/games/50%% \\\\$off/game\"\n"), "discord: its command");
            Check(!DiscordLaunch.WriteDesktopFile(folder, "123456", "My\nGame", "/games/50% $off/game", null), "discord: written once");
        }
        finally { if (Directory.Exists(folder)) Directory.Delete(folder, true); }
        Check(DiscordLaunch.SteamAddress("/home/a/.steam/steamapps/common/Game/game", 480) == "steam://rungameid/480"
              && DiscordLaunch.SteamAddress(@"C:\SteamLibrary\steamapps\common\Game\Game.exe", 480) is not null
              && DiscordLaunch.SteamAddress("/opt/game/game", 480) is null && DiscordLaunch.SteamAddress("/x/steamapps/common/g", 0) is null, "discord: a game on Steam starts through Steam");
    }

    private static async Task DiscordTalks()
    {
        if (OperatingSystem.IsWindows() && !Socket.OSSupportsUnixDomainSockets) return;
        var hub = SocialHub.Instance;
        hub.Reset();
        using var discord = new FakeDiscord();
        bool runs = false;
        var connection = new DiscordConnection("123456", async cancel => runs ? await discord.Open(cancel) : null,
                                               between: TimeSpan.FromMilliseconds(300), retry: TimeSpan.FromMilliseconds(30));
        var platform = new DiscordPlatform();
        try
        {
            platform.Connect(connection, new DiscordSettings { ApplicationId = "123456" });
            var status = new SocialStatus { Info = new PresenceInfo { Details = "first" }, Started = DateTimeOffset.UtcNow };
            platform.Update(status, true);
            await Task.Delay(80);
            Check(!DiscordStatus.IsConnected && DiscordStatus.User is null, "discord: not running, and nothing happens");

            // it starts later: the status set meanwhile is shown
            runs = true;
            await discord.Greet();
            var (_, set) = await discord.Read();
            Check((string?)set?["cmd"] == "SET_ACTIVITY" && (string?)set["args"]?["activity"]?["details"] == "first" && (int?)set["args"]?["pid"] == Environment.ProcessId, "discord: the status");
            Check(DiscordStatus.IsConnected && DiscordStatus.User is { Name: "Mason", Id: "53908232506183680", AvatarUrl: not null }, "discord: who is there");

            // many changes: only the newest, and not at once
            long at = Environment.TickCount64;
            for (int i = 0; i < 50; i++) platform.Update(status with { Info = new PresenceInfo { Details = $"step {i}" } }, true);
            (_, set) = await discord.Read();
            Check((string?)set?["args"]?["activity"]?["details"] == "step 49" && Environment.TickCount64 - at >= 200, "discord: the newest of many, a while later");
            platform.Update(null, true);
            (_, set) = await discord.Read();
            Check((string?)set?["cmd"] == "SET_ACTIVITY" && set["args"] is JsonObject args && args.ContainsKey("activity") && args["activity"] is null, "discord: nothing any more");

            // a ping, an answer that is an error, Join, someone who asks
            await discord.Write(DiscordConnection.Opcode.Ping, """{"a":1}""");
            var (opcode, pong) = await discord.Read();
            Check(opcode == DiscordConnection.Opcode.Pong && (int?)pong?["a"] == 1, "discord: answers a ping");
            await discord.Write(DiscordConnection.Opcode.Frame, """{"cmd":"SET_ACTIVITY","evt":"ERROR","data":{"code":4000,"message":"child is invalid"},"nonce":"3"}""");
            await discord.Write(DiscordConnection.Opcode.Frame, """{"cmd":"DISPATCH","evt":"ACTIVITY_JOIN","data":{"secret":"steam:77"}}""");
            await Until(() => Joining.Request is not null, "discord: Join was pressed");
            Check(Joining.Request is { Address: "steam:77", Platform: "discord" }, "discord: the address of the friend's game");
            await discord.Write(DiscordConnection.Opcode.Frame, """{"cmd":"DISPATCH","evt":"ACTIVITY_JOIN_REQUEST","data":{"user":{"id":"9","username":"nelly","global_name":null,"avatar":null}}}""");
            int asked = 0;
            await Until(() => (asked += hub.Update(new SessionView(), new SocialSettings(), 0).JoinAsked) == 1, "discord: someone asks to join");
            Check(Joining.Asks is [{ UserName: "nelly", UserId: "9" }], "discord: who asks");
            Joining.Asks[0].Accept();
            var (_, invite) = await discord.Read();
            Check((string?)invite?["cmd"] == "SEND_ACTIVITY_JOIN_INVITE" && (string?)invite["args"]?["user_id"] == "9", "discord: let in");
            connection.Answer("10", false);
            (_, invite) = await discord.Read();
            Check((string?)invite?["cmd"] == "CLOSE_ACTIVITY_JOIN_REQUEST", "discord: turned down");

            // Discord restarts: connected again, with the status as it is now
            platform.Update(status with { Info = new PresenceInfo { Details = "second" } }, true);
            await discord.Read();
            discord.Player!.Dispose();
            await discord.Greet();
            (_, set) = await discord.Read();
            Check((string?)set?["args"]?["activity"]?["details"] == "second", "discord: the status comes back");

            // an application Discord does not know: said once, not asked again
            await discord.Write(DiscordConnection.Opcode.Close, """{"code":4000,"message":"Invalid Client ID"}""");
            await connection.Running.WaitAsync(Patience);
            Check(!DiscordStatus.IsConnected, "discord: an unknown application ends it");

            // garbage instead of Discord
            using var other = new FakeDiscord();
            using var broken = new DiscordConnection("123456", other.Open, retry: TimeSpan.FromMilliseconds(30));
            broken.Start();
            await other.Accept();
            await other.Read();
            await other.Player!.WriteAsync(new byte[] { 1, 0, 0, 0, 255, 255, 255, 127 });
            await other.Accept();  // it let go and tries again
            broken.Dispose();
            await broken.Running.WaitAsync(Patience);
        }
        finally
        {
            platform.Stop();
            await connection.Running.WaitAsync(Patience);
            hub.Reset();
        }
        Check(DiscordStatus.Connection is null, "discord: let go");
    }

    // ------------------------------------------------------------------ Steam

    private static void SteamTexts()
    {
        Check(SteamPlatform.AddressIn("--connect steam:42") == "steam:42" && SteamPlatform.AddressIn("+connect play.example.com:7777") == "play.example.com:7777", "steam: the address of an invitation");
        Check(SteamPlatform.AddressIn("--validation --connect host:1 --user-data /etc") == "host:1", "steam: nothing else is taken from it");
        foreach (string? bad in new[] { null, "", "--connect", "--connect \"a", "--connect --rhi=webgpu", "steam:42", "--connect a;b" })
            Check(SteamPlatform.AddressIn(bad) is null, $"steam: no address in \"{bad}\"");
        var status = new SocialStatus
        {
            Info = new PresenceInfo { Details = " In a mine ", State = "Level 3" }, JoinAddress = "steam:42", PartyId = "abc", PartySize = 2,
        };
        var keys = SteamPlatform.Keys(status, "#Status");
        Check(keys["status"] == "In a mine - Level 3" && keys["steam_display"] == "#Status" && keys["connect"] == "--connect steam:42"
              && keys["steam_player_group"] == "abc" && keys["steam_player_group_size"] == "2", "steam: rich presence");
        Check(SteamPlatform.Keys(null, "#Status").Count == 0 && SteamPlatform.Keys(new SocialStatus(), "#Status").Count == 0, "steam: nothing to show");
        string cut = SteamPlatform.Keys(new SocialStatus { Info = new PresenceInfo { State = new string('ż', 300) } }, "")["status"];
        Check(Encoding.UTF8.GetByteCount(cut) is <= 255 and > 250 && cut.EndsWith('…'), "steam: a long text is cut");

        // what a game build takes along
        var before = EngineEnvironment.Current;
        string sdk = Path.Combine(Path.GetTempPath(), $"me-steam-sdk-{Environment.ProcessId}");
        string? variable = Environment.GetEnvironmentVariable("ME_STEAMWORKS_SDK");
        try
        {
            Environment.SetEnvironmentVariable("ME_STEAMWORKS_SDK", null);
            void Settings(string json) => EngineEnvironment.Set(EngineRole.Editor, Path.GetTempPath(), new JsonObject { ["Steam"] = JsonNode.Parse(json) });
            Settings($$"""{ "appId": 480, "sdkPath": {{System.Text.Json.JsonSerializer.Serialize(sdk)}} }""");
            var missing = JsonNode.Parse(SteamBuild.Handle("""{"op":"build.side","side":"client","platform":"Linux"}""")!)!;
            Check((bool?)missing["ok"] == true && missing["files"] is null && ((string?)missing["warnings"]?[0])!.Contains("libsteam_api.so"), "steam: a build without the SDK warns");
            string library = Path.Combine(sdk, "redistributable_bin", "linux64", "libsteam_api.so");
            Directory.CreateDirectory(Path.GetDirectoryName(library)!);
            File.WriteAllText(library, "");
            var built = SteamBuild.Side("client", "Linux");
            Check((string?)built["files"]?[0]?["from"] == library && (string?)built["files"]?[0]?["to"] == "libsteam_api.so" && built["warnings"] is null, "steam: the library goes into the build");
            Check((int?)built["sections"]?["Steam"]?["appId"] == 480 && built["sections"]?["Steam"]?["sdkPath"] is null, "steam: the developer's folder does not");
            Check(SteamBuild.Side("server", "Linux")["files"] is null && SteamBuild.Handle("""{"op":"other"}""") is null, "steam: nothing for a server");
            Settings("""{ "library": "/sdk/steam_api64.dll" }""");
            Check(SteamBuild.Library("Windows").From == "/sdk/steam_api64.dll" && SteamBuild.Library("macOS") == (null, "libsteam_api.dylib"), "steam: a library is for its own platform");
        }
        finally
        {
            Environment.SetEnvironmentVariable("ME_STEAMWORKS_SDK", variable);
            EngineEnvironment.Set(before.Role, before.ProjectDir, before.Settings, before.Modules, before.Args, before.Name);
            if (Directory.Exists(sdk)) Directory.Delete(sdk, true);
        }
    }

    /// <summary>The stand-in's switches (packages/me.steam/tests/FakeSteam.h).</summary>
    [StructLayout(LayoutKind.Sequential)]
    private unsafe struct FakeSteam
    {
        public byte Running, Owned, Restart;
        public ulong User, ConnectAs, FriendId;
        public uint SendRoom;
        public int Initialized, Shutdowns, RelayInits, Released, Received, OpenConnections, ListenSockets;
        public fixed byte Connect[256];
        public fixed byte Status[256];
        public int PresenceKeys, StatsStored;
        public fixed byte LaunchCommand[256];
        public fixed byte Invited[256];
    }

    private static async Task SteamWithoutSteam()
    {
        if (Environment.GetEnvironmentVariable("ME_TEST_FAKE_STEAM") is not { Length: > 0 } fake || Environment.GetEnvironmentVariable("ME_TEST_NATIVE") is not { Length: > 0 } native)
        {
            Check(!Steam.IsRunning && Steam.UserName is null && !SteamAchievements.Unlock("X") && SteamFriends.InThisGame().Count == 0 && !SteamStats.Set("x", 1), "steam: not there, and nothing fails");
            Console.WriteLine("    (the stand-in of Steam skipped: ctest sets ME_TEST_FAKE_STEAM and ME_TEST_NATIVE)");
            return;
        }
        // Windows looks for the libraries it needs beside it only when the path has backslashes (CMake gives slashes)
        (fake, native) = (Path.GetFullPath(fake), Path.GetFullPath(native));
        NativeLibrary.SetDllImportResolver(typeof(Steam).Assembly, (name, _, _) => name == "me.steam" ? NativeLibrary.Load(native) : IntPtr.Zero);
        var before = EngineEnvironment.Current;
        var hub = SocialHub.Instance;
        hub.Reset();
        try
        {
            EngineEnvironment.Set(EngineRole.Client, Path.GetTempPath(), new JsonObject { ["Steam"] = new JsonObject { ["appId"] = 480 } });
            SteamWithFake(fake, hub);
            // sign-in shares it: the ticket arrives though the game reads Steam's messages too
            var provider = new SteamProvider();
            var store = new SecureStore(Path.Combine(Path.GetTempPath(), "me-steam-test"));
            var credential = await provider.AcquireAsync(Acquire(provider, new JsonObject { ["appId"] = 480 }, store, true), default);
            Check(credential is { DisplayName: "Host" } && Encoding.UTF8.GetString(credential.Bytes) == "AB01FF", "steam: a ticket for signing in");
        }
        finally
        {
            hub.Reset();
            EngineEnvironment.Set(before.Role, before.ProjectDir, before.Settings, before.Modules, before.Args, before.Name);
        }
    }

    private static unsafe void SteamWithFake(string fake, SocialHub hub)
    {
        // the stand-in is asked for by name first, so the same one is loaded by the package
        IntPtr library = NativeLibrary.Load(fake);
        var steam = ((delegate* unmanaged[Cdecl]<FakeSteam*>)NativeLibrary.GetExport(library, "fakeSteamControl"))();
        var post = (delegate* unmanaged[Cdecl]<int, void*, int, void>)NativeLibrary.GetExport(library, "fakeSteamPost");
        static string Text(byte* text) => Marshal.PtrToStringUTF8((IntPtr)text) ?? "";
        Encoding.UTF8.GetBytes("--connect steam:55\0").CopyTo(new Span<byte>(steam->LaunchCommand, 256));
        steam->Running = 0;
        var started = Steam.Start(480, [fake]);
        Check(started == SteamStart.NoSteam && !Steam.IsRunning && Steam.Problem!.Contains("not running"), $"steam: Steam does not run ({started}: {Steam.Problem})");
        Check(Steam.UserName is null && Steam.AppId == 0 && !Steam.OpenOverlay() && !SteamAchievements.Unlock("FIRST_WIN"), "steam: ...and nothing fails");
        steam->Running = 1;

        hub.SetPlatforms([typeof(SteamPlatform)]);
        hub.ClientStarted();
        var view = new SessionView { Mode = SessionMode.Local, Open = true, PlatformAddress = "steam:42" };
        Presence.Set(new PresenceInfo { Details = "Żółw" });
        var frame = hub.Update(view, new SocialSettings(), 0);
        Check(Steam.IsRunning && Steam.Problem is null && Steam.UserId == steam->User && Steam.UserName == "Host" && Steam.Language == "polish" && Steam.AppId == 480, "steam: who and what");
        Check(frame.JoinRequested && hub.Update(view, new SocialSettings(), 0).Connect == "steam:55", "steam: the game was started by Join game");
        Check(Text(steam->Connect) == "--connect steam:42" && Text(steam->Status) == "Żółw" && steam->PresenceKeys == 5, "steam: the status is set");
        Check(Joining.Invite() && Text(steam->Invited) == "--connect steam:42", "steam: the window for invitations");
        Check(SteamFriends.Invite(steam->FriendId) && !Steam.IsDlcInstalled(480) && Steam.IsDlcInstalled(481), "steam: inviting a friend, DLC");
        Check(SteamFriends.InThisGame() is [{ Name: "Zoë", Status: "In a mine", JoinAddress: "steam:76561197960287931" }], "steam: friends in this game");

        // Steam's messages
        byte* data = stackalloc byte[264];
        new Span<byte>(data, 264).Clear();
        *(ulong*)data = steam->FriendId;
        Encoding.UTF8.GetBytes("--connect steam:76561197960287931").CopyTo(new Span<byte>(data + 8, 256));
        post(337, data, 264);
        hub.Update(view, new SocialSettings(), 1);
        Check(Joining.Request is { Address: "steam:76561197960287931", FriendName: "Zoë", Platform: "steam" }, "steam: a friend was joined while playing");
        Joining.Request!.Dismiss();
        int seen = 0;
        void Count(int id, byte[] bytes) { if (id == 9999 && bytes.Length == 9000) seen++; }
        Steam.MessageReceived += Count;
        byte* big = stackalloc byte[9000];
        post(9999, big, 9000);
        byte on = 1;
        post(331, &on, 1);
        hub.Update(view, new SocialSettings(), 2);
        Steam.MessageReceived -= Count;
        Check(seen == 1 && Steam.IsOverlayOpen, "steam: other messages, long ones, the overlay");

        // achievements at once, statistics now and then and at the end
        Check(!SteamAchievements.IsUnlocked("FIRST_WIN") && SteamAchievements.Unlock("FIRST_WIN") && SteamAchievements.IsUnlocked("FIRST_WIN") && !SteamAchievements.Unlock("NO_SUCH"), "steam: achievements");
        hub.Update(view, new SocialSettings(), 3);
        Check(steam->StatsStored == 1 && SteamStats.Add("kills", 2) && SteamStats.Add("kills", 1) && SteamStats.Get("kills") == 3 && SteamStats.Set("best", 1.5f) && SteamStats.Get("best", 0f) == 1.5f, "steam: statistics");
        hub.Update(view, new SocialSettings(), 4);
        Check(steam->StatsStored == 1, "steam: not written every frame");
        hub.ClientStopped();
        Check(steam->StatsStored == 2, "steam: written when the client ends");
        Presence.Clear();
        hub.Update(new SessionView(), new SocialSettings(), 5);
        Check(Text(steam->Connect) == "" && Text(steam->Status) == "" && steam->PresenceKeys == 0, "steam: the status is taken back");
        Check(Steam.Function("ISteamNoSuch_Thing") == IntPtr.Zero && Steam.Interface("SteamUser") != IntPtr.Zero, "steam: functions by name");
    }
}
