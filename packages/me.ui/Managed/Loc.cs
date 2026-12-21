using System.Globalization;
using System.Runtime.InteropServices;
using System.Text;

namespace MultiEngine;

/// <summary>One language the game has a string table for (<c>Assets/Localization/&lt;code&gt;.json</c>).</summary>
/// <param name="Code">The language code, e.g. <c>"pl"</c> or <c>"pt-BR"</c>: what <see cref="Loc.Language"/> takes.</param>
/// <param name="Name">The language's name in itself (<c>"Polski"</c>): what a language menu shows.</param>
/// <param name="EnglishName">The language's name in English (<c>"Polish"</c>), empty when the table has none.</param>
public readonly record struct LocLanguage(string Code, string Name, string EnglishName);

/// <summary>
/// Texts by keys in the player's language: the string tables in <c>Assets/Localization/&lt;code&gt;.json</c>
/// (<c>{"code": "pl", "name": "Polski", "strings": {"menu.play": "Graj"}}</c>).
/// </summary>
/// <remarks>
/// <para>UI documents use keys directly: a text <c>"@menu.play"</c>, <c>"{@hud.ammo}: {Weapon.ammo}"</c> in a binding, a
/// dropdown option <c>"@quality.low"</c>, and <see cref="Ui.SetText"/> with <c>"@key"</c>. Every shown text follows a change
/// of <see cref="Language"/> at once, no code needed. A localized string may hold bindings and variables itself
/// (<c>"PŻ {Health.current}"</c>, <c>"{$count} przedmiotów"</c>), so word order can differ between languages.</para>
/// <para>A key is looked up in the current language, then its base language (<c>pt-BR</c> → <c>pt</c>), then the fallback
/// language (English, or the first table). A key no table has comes back as the key itself, so a missing string is easy to see.</para>
/// <para>The first language is the operating system's when the game has a table for it; save the player's choice
/// (e.g. in <c>Prefs</c>) and set <see cref="Language"/> when the game starts. On a server every call returns the key.</para>
/// </remarks>
/// <example>
/// <code>
/// Loc.Language = Prefs.GetString("language", Loc.Language);
/// string title = Loc.Get("menu.title");
/// string price = Loc.Get("shop.price", ("gold", item.Price));   // "Costs {$gold} gold"
/// foreach (var lang in Loc.Languages) options.Add(lang.Name);
/// </code>
/// </example>
public static unsafe class Loc
{
    private const string Lib = "me.ui";

    [DllImport(Lib, EntryPoint = "meUiLocGet")] private static extern int NativeGet(byte* key, byte** names, byte** values, int count, byte* buffer, int capacity);
    [DllImport(Lib, EntryPoint = "meUiLocHas")] private static extern int NativeHas(byte* key);
    [DllImport(Lib, EntryPoint = "meUiLocSetLanguage")] private static extern void NativeSetLanguage(byte* code);
    [DllImport(Lib, EntryPoint = "meUiLocLanguage")] private static extern int NativeLanguage(byte* buffer, int capacity);
    [DllImport(Lib, EntryPoint = "meUiLocLanguages")] private static extern int NativeLanguages(byte* buffer, int capacity);
    [DllImport(Lib, EntryPoint = "meUiLocVersion")] private static extern ulong NativeVersion();

    // The UI package lives in game clients and the editor; a server has no string tables.
    private static bool Available => !(CurrentWorld.Exists && CurrentWorld.IsServer);

    /// <summary>The language texts are shown in: the code of its table (<c>"pl"</c>), or the fallback language when
    /// there is none for the chosen one. Setting it changes every text of every document at once.</summary>
    public static string Language
    {
        get => Available ? ReadText(NativeLanguage) : "";
        set
        {
            if (!Available) return;
            fixed (byte* p = Zero(value)) NativeSetLanguage(p);
        }
    }

    /// <summary>Grows every time texts may read differently (another language, a string table changed on disk): compare it
    /// to redo texts that code built itself.</summary>
    public static ulong Version => Available ? NativeVersion() : 0;

    /// <summary>The languages the game has string tables for, sorted by code.</summary>
    public static IReadOnlyList<LocLanguage> Languages
    {
        get
        {
            var list = new List<LocLanguage>();
            if (!Available) return list;
            foreach (string line in ReadText(NativeLanguages).Split('\n', StringSplitOptions.RemoveEmptyEntries))
            {
                string[] f = line.Split('\t');
                list.Add(new LocLanguage(f[0], f.Length > 1 && f[1].Length > 0 ? f[1] : f[0], f.Length > 2 ? f[2] : ""));
            }
            return list;
        }
    }

    /// <summary>Whether a key has a string in the current language, its base language or the fallback.</summary>
    /// <param name="key">The key, without <c>@</c> (<c>"menu.play"</c>).</param>
    public static bool Has(string key)
    {
        if (!Available || string.IsNullOrEmpty(key)) return false;
        fixed (byte* p = Zero(key)) return NativeHas(p) != 0;
    }

    /// <summary>The string of a key in the current language (the key itself when no table has it). Bindings to variables
    /// in it (<c>{$gold}</c>, also with formats: <c>{$share:%}</c>, <c>{$time:t}</c>) take the values given here; keys in it
    /// (<c>{@unit.gold}</c>) are resolved too.</summary>
    /// <param name="key">The key, without <c>@</c> (<c>"shop.price"</c>).</param>
    /// <param name="values">Values of the string's <c>{$name}</c> variables: <c>("gold", 30)</c>.</param>
    /// <returns>The text to show.</returns>
    public static string Get(string key, params (string Name, object? Value)[] values)
    {
        if (string.IsNullOrEmpty(key)) return "";
        if (!Available) return key;
        int count = values.Length;
        var pinned = new List<GCHandle>(count * 2 + 1);
        try
        {
            byte* Pin(string s)
            {
                var bytes = Zero(s);
                var h = GCHandle.Alloc(bytes, GCHandleType.Pinned);
                pinned.Add(h);
                return (byte*)h.AddrOfPinnedObject();
            }
            byte** names = stackalloc byte*[Math.Max(1, count)];
            byte** texts = stackalloc byte*[Math.Max(1, count)];
            for (int i = 0; i < count; i++)
            {
                names[i] = Pin(values[i].Name);
                texts[i] = Pin(values[i].Value switch
                {
                    null => "",
                    bool b => b ? "1" : "0",
                    IFormattable f => f.ToString(null, CultureInfo.InvariantCulture),
                    var v => v.ToString() ?? "",
                });
            }
            byte* k = Pin(key);
            int length = NativeGet(k, names, texts, count, null, 0);
            if (length <= 0) return "";
            var buffer = new byte[length + 1];
            fixed (byte* p = buffer) NativeGet(k, names, texts, count, p, buffer.Length);
            return Encoding.UTF8.GetString(buffer, 0, length);
        }
        finally
        {
            foreach (var h in pinned) h.Free();
        }
    }

    private delegate int Reader(byte* buffer, int capacity);

    private static string ReadText(Reader read)
    {
        int length = read(null, 0);
        if (length <= 0) return "";
        var buffer = new byte[length + 1];
        fixed (byte* p = buffer) read(p, buffer.Length);
        return Encoding.UTF8.GetString(buffer, 0, length);
    }

    private static byte[] Zero(string? text)
    {
        text ??= "";
        var bytes = new byte[Encoding.UTF8.GetByteCount(text) + 1];
        Encoding.UTF8.GetBytes(text, 0, text.Length, bytes, 0);
        return bytes;
    }
}
