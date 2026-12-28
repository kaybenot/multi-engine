using System.Runtime.InteropServices;
using MultiEngine.Social;
using MultiEngine.Steamworks;

namespace MultiEngine;

/// <summary>A friend of the player on Steam who plays this game now.</summary>
/// <param name="Id">Their SteamID64.</param>
/// <param name="Name">Their name on Steam.</param>
/// <param name="Status">What their game says they do (its <see cref="Presence"/>); null when it says nothing.</param>
/// <param name="JoinAddress">What <see cref="Session.Connect"/> joins their game with; null when nobody can join it.</param>
public sealed record SteamFriend(ulong Id, string Name, string? Status, string? JoinAddress);

/// <summary>The player's friends on Steam: who plays this game, and inviting them.</summary>
/// <example>
/// A list of games to join in the main menu:
/// <code>
/// foreach (var friend in SteamFriends.InThisGame())
///     if (friend.JoinAddress is { } address) AddRow($"{friend.Name}: {friend.Status}", onClick: () =&gt; Session.Connect(address));
/// </code>
/// </example>
public static unsafe class SteamFriends
{
    private const int Friends = 0x04;  // k_EFriendFlagImmediate

    [StructLayout(LayoutKind.Sequential)]
    private struct GameInfo  // FriendGameInfo_t
    {
        public ulong Game;
        public uint Address;
        public ushort Port, QueryPort;
        public ulong Lobby;
    }

    /// <summary>
    /// Friends who play this game now. It asks Steam about every friend: call it when a menu opens or every few seconds, not
    /// every frame.
    /// </summary>
    public static IReadOnlyList<SteamFriend> InThisGame()
    {
        var list = new List<SteamFriend>();
        uint app = Steam.AppId;
        if (app == 0 || !SteamNative.Find("SteamFriends", "GetFriendCount", out var self, out var count) ||
            !SteamNative.Find("SteamFriends", "GetFriendByIndex", out _, out var byIndex) ||
            !SteamNative.Find("SteamFriends", "GetFriendGamePlayed", out _, out var played)) return list;
        int friends = ((delegate* unmanaged[Cdecl]<IntPtr, int, int>)count)(self, Friends);
        for (int i = 0; i < friends; i++)
        {
            ulong id = ((delegate* unmanaged[Cdecl]<IntPtr, int, int, ulong>)byIndex)(self, i, Friends);
            GameInfo info = default;
            if (((delegate* unmanaged[Cdecl]<IntPtr, ulong, GameInfo*, byte>)played)(self, id, &info) == 0) continue;
            if ((info.Game & 0xFFFFFF) != app) continue;  // the low 24 bits are the app id
            list.Add(new SteamFriend(id, NameOf(id) ?? id.ToString(), Rich(id, "status"), SteamPlatform.AddressIn(Rich(id, "connect"))));
        }
        return list;
    }

    /// <summary>The name of a player Steam knows here; null without Steam.</summary>
    /// <param name="id">Their SteamID64.</param>
    public static string? NameOf(ulong id) => SteamNative.Find("SteamFriends", "GetFriendPersonaName", out var self, out var f)
        ? SteamNative.Text(((delegate* unmanaged[Cdecl]<IntPtr, ulong, byte*>)f)(self, id)) : null;

    /// <summary>Invites one friend into the player's game, without a window (<see cref="Joining.Invite"/> opens Steam's own).</summary>
    /// <param name="id">Their SteamID64.</param>
    /// <returns>False without Steam, or when friends cannot join now (<see cref="Joining.Problem"/>).</returns>
    public static bool Invite(ulong id)
    {
        if (Joining.SharedAddress is not { } address || !SteamNative.Find("SteamFriends", "InviteUserToGame", out var self, out var f)) return false;
        fixed (byte* text = SteamNative.Utf8(SteamPlatform.ConnectString(address)))
            return ((delegate* unmanaged[Cdecl]<IntPtr, ulong, byte*, byte>)f)(self, id, text) != 0;
    }

    private static string? Rich(ulong id, string key)
    {
        if (!SteamNative.Find("SteamFriends", "GetFriendRichPresence", out var self, out var f)) return null;
        fixed (byte* text = SteamNative.Utf8(key))
            return SteamNative.Text(((delegate* unmanaged[Cdecl]<IntPtr, ulong, byte*, byte*>)f)(self, id, text)) is { Length: > 0 } value ? value : null;
    }
}
