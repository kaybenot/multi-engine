using MultiEngine.Interop;

namespace MultiEngine;

/// <summary>Writes into the engine log (and from there into the editor console).</summary>
public static class Log
{
    /// <summary>Details for debugging (hidden in the console unless its filter shows Debug).</summary>
    /// <param name="message">The text; the editor prefixes it with the world it came from.</param>
    public static void Debug(string message) => Native.Log(0, message);
    /// <summary>Normal information.</summary>
    /// <param name="message">The text.</param>
    /// <example>
    /// <code>
    /// Log.Info($"{player} joined, {World.Query&lt;Health&gt;().Length} entities alive");
    /// </code>
    /// </example>
    public static void Info(string message) => Native.Log(1, message);
    /// <summary>Something unexpected that the game survives (shown in yellow).</summary>
    /// <param name="message">The text.</param>
    public static void Warn(string message) => Native.Log(2, message);
    /// <summary>A failure (shown in red; the editor's status bar counts them).</summary>
    /// <param name="message">The text.</param>
    public static void Error(string message) => Native.Log(3, message);
}
