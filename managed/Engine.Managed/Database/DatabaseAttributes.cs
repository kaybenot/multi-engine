namespace MultiEngine;

/// <summary>
/// Optional: names the database table of a record class (default: the class name). Any class
/// with a key can be saved with <see cref="Database.Save{T}(T)"/>; the attribute only fixes the
/// table name, so renaming or moving the class keeps its data.
/// </summary>
/// <example>
/// <code>
/// [Persistent("players")]
/// public sealed class PlayerSave
/// {
///     [Key] public string Account = "";
///     [Indexed] public string Name = "";
///     public int Level = 1;
///     public Vector3 Position;
///     public List&lt;ItemStack&gt; Inventory = new();
/// }
/// </code>
/// </example>
[AttributeUsage(AttributeTargets.Class, Inherited = false)]
public sealed class PersistentAttribute : Attribute
{
    /// <summary>The table is named after the class.</summary>
    public PersistentAttribute() { }
    /// <summary>An explicit table name.</summary>
    /// <param name="table">Table name: letters, digits and underscores.</param>
    public PersistentAttribute(string table) { Table = table; }
    /// <summary>The explicit table name, or null for the class name.</summary>
    public string? Table { get; }
}

/// <summary>
/// The field or property that identifies a record in its table (the primary key). Allowed types:
/// <c>string</c>, <c>Guid</c>, <c>int</c>, <c>long</c>. A record without [Key] uses its member
/// named <c>Id</c>.
/// </summary>
[AttributeUsage(AttributeTargets.Field | AttributeTargets.Property, Inherited = true)]
public sealed class KeyAttribute : Attribute { }

/// <summary>
/// Stores the member in its own table column with a database index, so queries that filter or
/// sort by it (<c>Db.Query&lt;PlayerSave&gt;().Where(p =&gt; p.Name == name)</c>) do not read the whole
/// table. Queries work on every member without it too, just slower on big tables. Only top-level
/// members of simple types (numbers, bool, string, enum, Guid, DateTime) can be indexed. Adding
/// [Indexed] to an existing member fills the new column from the saved records automatically.
/// </summary>
[AttributeUsage(AttributeTargets.Field | AttributeTargets.Property, Inherited = true)]
public sealed class IndexedAttribute : Attribute
{
    /// <summary>No two records may have the same value (e.g. character names). A save that breaks this is rejected and logged.</summary>
    public bool Unique { get; set; }
}
