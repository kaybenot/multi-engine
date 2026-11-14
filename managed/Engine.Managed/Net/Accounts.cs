using System.Text;
using MultiEngine.Interop;
using MultiEngine.Runtime;

namespace MultiEngine;

/// <summary>Reads players' accounts from the C++ side (the ServerHost keeps them with the connections).</summary>
internal static unsafe class Accounts
{
    public static Account? Of(Player player)
    {
        if (!player.IsValid || Native.Api == null) return null;
        return WorldContext.Current switch
        {
            ServerContext server => FromProcess(server.Process, player.Id),
            GlobalContext global => FromProcess(global.Process, player.Id),
            ClientContext client when client.Net.Self == player => Read((buffer, capacity) => Native.Api->ClientAccount((void*)client.NativeHost, buffer, capacity)),
            _ => null,
        };
    }

    /// <summary>The account of a player of a server process (me::IInstanceHost*), or null.</summary>
    public static Account? FromProcess(void* process, uint player) =>
        process == null ? null : Read((buffer, capacity) => Native.Api->ProcessAccount(process, player, buffer, capacity));

    private delegate uint Reader(byte* buffer, uint capacity);

    private static Account? Read(Reader read)
    {
        Span<byte> stack = stackalloc byte[1024];
        uint length;
        fixed (byte* p = stack) length = read(p, (uint)stack.Length);
        if (length == 0) return null;
        if (length <= stack.Length) return Account.FromJson(Encoding.UTF8.GetString(stack[..(int)length]));
        var heap = new byte[length];
        fixed (byte* p = heap) length = Math.Min(length, read(p, (uint)heap.Length));
        return Account.FromJson(Encoding.UTF8.GetString(heap, 0, (int)length));
    }
}
