using MultiEngine;

namespace Samples.Chat;

// Client side of the Chat sample: press T in the game view to send a greeting; lines from the
// server appear in the console. With several clients in Play mode every client logs every line.
public sealed class ChatClientSystem : ClientSystem
{
    public override void OnTick(float dt)
    {
        if (Input.HasFocus && Input.WasPressed(Key.T))
            Net.Send(new SayRequest($"hello from client {ClientIndex}"));
    }

    [Handler]
    void OnChatLine(ChatLine line)
    {
        string who = line.From.IsValid ? line.From.ToString() : "server";
        Log.Info($"[chat] client {ClientIndex} got <{who}> {line.Text}");
    }
}
