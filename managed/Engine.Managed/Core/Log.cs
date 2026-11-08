using MultiEngine.Interop;

namespace MultiEngine;

/// <summary>Writes into the engine log (and from there into the editor console).</summary>
public static class Log
{
    public static void Debug(string message) => Native.Log(0, message);
    public static void Info(string message) => Native.Log(1, message);
    public static void Warn(string message) => Native.Log(2, message);
    public static void Error(string message) => Native.Log(3, message);
}
