using System.Data.Common;

namespace MultiEngine.DatabaseDrivers;

/// <summary>
/// The ADO.NET drivers shipped with the engine. Engine.Managed finds this class by name
/// (MultiEngine.DatabaseDrivers.Drivers, Engine.DatabaseDrivers) and asks it for a factory.
/// </summary>
public static class Drivers
{
    /// <summary>The driver of a provider ("sqlite", "postgres", "mysql"), or null if unknown.</summary>
    public static DbProviderFactory? Get(string provider) => provider switch
    {
        "sqlite" => Microsoft.Data.Sqlite.SqliteFactory.Instance,
        "postgres" => Npgsql.NpgsqlFactory.Instance,
        "mysql" => MySqlConnector.MySqlConnectorFactory.Instance,
        _ => null,
    };

    /// <summary>Driver versions, for the log and the editor's About box.</summary>
    public static string Describe() =>
        $"Microsoft.Data.Sqlite {Version(typeof(Microsoft.Data.Sqlite.SqliteConnection))}, " +
        $"Npgsql {Version(typeof(Npgsql.NpgsqlConnection))}, " +
        $"MySqlConnector {Version(typeof(MySqlConnector.MySqlConnection))}";

    private static string Version(Type type) => type.Assembly.GetName().Version?.ToString(3) ?? "?";
}
