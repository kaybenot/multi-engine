using MultiEngine;

namespace Samples.Chat;

// Server side of the Chat sample: checks what a client sends (never trust a client) and
// broadcasts it to everybody connected.
public sealed class ChatServerSystem : ServerSystem
{
    [Handler]
    void OnSay(Player from, SayRequest msg)
    {
        string text = ((string)msg.Text).Trim();
        if (text.Length == 0) return;
        Net.Broadcast(new ChatLine(from, text));
    }

    public override void OnPlayerConnected(Player player) => Net.Broadcast(new ChatLine(Player.None, $"{player} joined"));
}
