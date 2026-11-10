using System.Reflection;
using System.Runtime.Loader;

namespace MultiEngine;

/// <summary>
/// Names the class that represents a package's C# assembly to the engine
/// (<c>[assembly: PackageAssembly(typeof(PhysicsPackage))]</c>). Optional: an assembly without it
/// still has its components, systems and types found; the class only adds hooks.
/// </summary>
[AttributeUsage(AttributeTargets.Assembly)]
public sealed class PackageAssemblyAttribute : Attribute
{
    /// <summary>A class derived from <see cref="ManagedPackage"/> with a parameterless constructor.</summary>
    public Type Type { get; }

    /// <summary>Names the package class of this assembly.</summary>
    /// <param name="type">A class derived from <see cref="ManagedPackage"/>.</param>
    public PackageAssemblyAttribute(Type type) => Type = type;
}

/// <summary>
/// The C# side of a package (package.json "managed": the assemblies). Its assemblies are loaded
/// with the engine's own (never unloaded) when the package is enabled, before the game's code;
/// their [Component] types, systems and events work like the game's.
/// One instance per process, created on first load.
/// </summary>
/// <example>
/// <code>
/// [assembly: PackageAssembly(typeof(InventoryPackage))]
///
/// public sealed class InventoryPackage : ManagedPackage
/// {
///     public override string Id =&gt; "com.example.inventory";
///     public override void OnTypesLoaded(IReadOnlyList&lt;Type&gt; types)
///     {
///         // find the game's classes that implement something of this package
///     }
/// }
/// </code>
/// </example>
public abstract class ManagedPackage
{
    /// <summary>The package id (package.json "id").</summary>
    public abstract string Id { get; }

    /// <summary>The game's types were loaded (start, after every script build): every type of the
    /// game's assemblies and of the enabled packages' assemblies.</summary>
    /// <param name="types">All types the engine knows.</param>
    public virtual void OnTypesLoaded(IReadOnlyList<Type> types) { }

    /// <summary>The game's assemblies are about to be unloaded (hot reload, another project): drop
    /// every reference to their types (caches, delegates, instances).</summary>
    public virtual void OnTypesUnloading() { }

    /// <summary>A request from the package's C++ editor or runtime code (JSON in, JSON out); null =
    /// not handled. Runs on the caller's thread.</summary>
    /// <param name="json">The request.</param>
    /// <returns>The answer, as JSON.</returns>
    public virtual string? HandleRequest(string json) => null;
}
