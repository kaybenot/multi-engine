using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text;
using MultiEngine.Runtime;

namespace MultiEngine.Authentication;

/// <summary>
/// Encrypted storage for what keeps a player signed in (refresh tokens, a guest's device id). Never
/// in <see cref="Prefs"/>: prefs are plain JSON anyone can read or copy.
/// </summary>
/// <remarks>
/// <para><b>Windows:</b> DPAPI (<c>CryptProtectData</c>, the current user's scope): only this Windows
/// account on this machine can decrypt it; a copied file is useless elsewhere.</para>
/// <para><b>Linux, macOS (fallback):</b> AES-GCM with a random key kept in a file only the user can
/// read (mode 0600), next to the data (also 0600). This protects against files leaking (backups,
/// sharing the folder, other users of the machine), not against programs running as the same user;
/// the system keyring (libsecret, Keychain) is the stronger option to add when needed.</para>
/// <para><b>Where:</b> game builds: the user's folder of the game (<c>%APPDATA%\Company\Game\Auth</c>,
/// <c>~/.config/Company/Game/Auth</c>; <c>--user-data</c> moves it; other players of the screen: <c>Player2</c>, ... in it); play mode: the project's
/// <c>Saved/Auth/Client&lt;n&gt;</c>, one per test client.</para>
/// </remarks>
public sealed class SecureStore
{
    private readonly string _folder;
    private readonly string _scope;

    /// <summary>A store in a folder (tests); the engine gives providers theirs (<see cref="AcquireContext.Store"/>).</summary>
    /// <param name="folder">Where the files go.</param>
    /// <param name="scope">A prefix of every key (the provider's id).</param>
    public SecureStore(string folder, string scope = "")
    {
        _folder = folder;
        _scope = scope;
    }

    /// <summary>The folder the files are in.</summary>
    public string Folder => _folder;

    /// <summary>The same folder, keys prefixed with <paramref name="scope"/> (one provider's part).</summary>
    /// <param name="scope">The prefix.</param>
    public SecureStore For(string scope) => new(_folder, _scope.Length == 0 ? scope : _scope + "." + scope);

    /// <summary>Stores bytes under a key (replacing what was there).</summary>
    /// <param name="key">Letters, digits, '-', '_', '.'.</param>
    /// <param name="data">What to keep.</param>
    public void Save(string key, byte[] data)
    {
        Directory.CreateDirectory(_folder);
        string file = FileOf(key);
        byte[] sealedBytes = Protect(data);
        string temp = file + ".tmp";
        File.WriteAllBytes(temp, sealedBytes);
        RestrictToUser(temp);
        File.Move(temp, file, overwrite: true);
    }

    /// <summary>Stores text under a key.</summary>
    /// <param name="key">The key.</param>
    /// <param name="text">What to keep.</param>
    public void SaveText(string key, string text) => Save(key, Encoding.UTF8.GetBytes(text));

    /// <summary>What is stored under a key, or null (nothing there, or it cannot be decrypted: another user or machine).</summary>
    /// <param name="key">The key.</param>
    public byte[]? Load(string key)
    {
        string file = FileOf(key);
        if (!File.Exists(file)) return null;
        try { return Unprotect(File.ReadAllBytes(file)); }
        catch (Exception ex) when (ex is CryptographicException or IOException or UnauthorizedAccessException)
        {
            Log.Warn($"auth: stored {key} cannot be read ({ex.Message}); signing in again");
            return null;
        }
    }

    /// <summary>The text stored under a key, or null.</summary>
    /// <param name="key">The key.</param>
    public string? LoadText(string key) => Load(key) is { } bytes ? Encoding.UTF8.GetString(bytes) : null;

    /// <summary>Forgets a key.</summary>
    /// <param name="key">The key.</param>
    public void Delete(string key)
    {
        try { File.Delete(FileOf(key)); }
        catch (IOException) { }
    }

    private string FileOf(string key)
    {
        string name = _scope.Length == 0 ? key : _scope + "." + key;
        foreach (char c in name)
            if (!(char.IsAsciiLetterOrDigit(c) || c is '-' or '_' or '.'))
                throw new ArgumentException($"a secure store key may hold letters, digits, '-', '_' and '.': {name}", nameof(key));
        return Path.Combine(_folder, name + ".bin");
    }

    // ------------------------------------------------------------------ the folder of this process

    /// <summary>The store of a client: the user's folder of the game (builds) or Saved/Auth/Client&lt;n&gt; (play mode).</summary>
    internal static SecureStore ForClient(int clientIndex)
    {
        string? userData = EngineEnvironment.Arg("userData");
        string folder = EngineEnvironment.Role == EngineRole.Editor
            ? Path.Combine(EngineEnvironment.SavedDir, "Auth", $"Client{clientIndex}")
            : Path.Combine(userData ?? PrefsLocation.UserFolder(), "Auth");
        // the others on a game client's screen (LocalPlayers) stay signed in as themselves
        if (EngineEnvironment.Role != EngineRole.Editor && clientIndex > 0) folder = Path.Combine(folder, $"Player{clientIndex + 1}");
        return new SecureStore(folder);
    }

    // ------------------------------------------------------------------ encryption

    private static readonly byte[] s_entropy = Encoding.UTF8.GetBytes("MultiEngine.Auth.SecureStore.v1");

    private byte[] Protect(byte[] data)
    {
        if (OperatingSystem.IsWindows()) return Dpapi.Protect(data, s_entropy);
        byte[] key = FallbackKey();
        byte[] nonce = RandomNumberGenerator.GetBytes(12), tag = new byte[16], cipher = new byte[data.Length];
        using (var aes = new AesGcm(key, 16)) aes.Encrypt(nonce, data, cipher, tag, s_entropy);
        return [.. nonce, .. tag, .. cipher];
    }

    private byte[] Unprotect(byte[] sealedBytes)
    {
        if (OperatingSystem.IsWindows()) return Dpapi.Unprotect(sealedBytes, s_entropy);
        if (sealedBytes.Length < 28) throw new CryptographicException("too short");
        byte[] key = FallbackKey(), plain = new byte[sealedBytes.Length - 28];
        using var aes = new AesGcm(key, 16);
        aes.Decrypt(sealedBytes.AsSpan(0, 12), sealedBytes.AsSpan(28), sealedBytes.AsSpan(12, 16), plain, s_entropy);
        return plain;
    }

    private byte[] FallbackKey()
    {
        string file = Path.Combine(_folder, ".key");
        if (File.Exists(file))
        {
            byte[] existing = File.ReadAllBytes(file);
            if (existing.Length == 32) return existing;
        }
        byte[] key = RandomNumberGenerator.GetBytes(32);
        Directory.CreateDirectory(_folder);
        File.WriteAllBytes(file, key);
        RestrictToUser(file);
        return key;
    }

    private static void RestrictToUser(string file)
    {
        if (!OperatingSystem.IsWindows()) File.SetUnixFileMode(file, UnixFileMode.UserRead | UnixFileMode.UserWrite);
    }

    /// <summary>CryptProtectData / CryptUnprotectData (crypt32.dll), the current user's scope.</summary>
    private static unsafe class Dpapi
    {
        [StructLayout(LayoutKind.Sequential)]
        private struct Blob
        {
            public int Size;
            public byte* Data;
        }

        private const int UiForbidden = 0x1;

        [DllImport("crypt32.dll", SetLastError = true)]
        private static extern int CryptProtectData(Blob* input, char* description, Blob* entropy, void* reserved, void* prompt, int flags, Blob* output);

        [DllImport("crypt32.dll", SetLastError = true)]
        private static extern int CryptUnprotectData(Blob* input, char** description, Blob* entropy, void* reserved, void* prompt, int flags, Blob* output);

        [DllImport("kernel32.dll")]
        private static extern IntPtr LocalFree(IntPtr memory);

        public static byte[] Protect(byte[] data, byte[] entropy) => Run(data, entropy, protect: true);
        public static byte[] Unprotect(byte[] data, byte[] entropy) => Run(data, entropy, protect: false);

        private static byte[] Run(byte[] data, byte[] entropy, bool protect)
        {
            fixed (byte* d = data, e = entropy)
            {
                Blob input = new() { Size = data.Length, Data = d }, salt = new() { Size = entropy.Length, Data = e }, output = default;
                int ok = protect ? CryptProtectData(&input, null, &salt, null, null, UiForbidden, &output)
                                 : CryptUnprotectData(&input, null, &salt, null, null, UiForbidden, &output);
                if (ok == 0) throw new CryptographicException($"DPAPI failed (error {Marshal.GetLastWin32Error()})");
                try { return new ReadOnlySpan<byte>(output.Data, output.Size).ToArray(); }
                finally { LocalFree((IntPtr)output.Data); }
            }
        }
    }
}
