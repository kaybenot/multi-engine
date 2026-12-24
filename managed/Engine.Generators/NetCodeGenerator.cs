using System.Collections.Generic;
using System.Globalization;
using System.Linq;
using System.Text;
using System.Threading;
using Microsoft.CodeAnalysis;
using Microsoft.CodeAnalysis.CSharp;
using Microsoft.CodeAnalysis.CSharp.Syntax;

namespace MultiEngine.Generators
{
    /// <summary>
    /// Generates, at compile time:
    ///  - for [Component] structs: ComponentName + GetFieldLayout() (exact field offsets/sizes,
    ///    wire encoding and sync mode), which the C++ engine uses to replicate them generically;
    ///  - for [Event] structs: EventName + GetFieldLayout() (the editor shows any event's fields);
    ///  - for [ServerRpc]/[ClientRpc] records: RpcId, Write(ref NetWriter), Read(ref NetReader).
    /// So adding a networked feature never requires hand-written serialization code.
    /// </summary>
    [Generator(LanguageNames.CSharp)]
    public sealed class NetCodeGenerator : IIncrementalGenerator
    {
        private const string Ns = "global::MultiEngine.";
        private const string UnsafeCls = "global::System.Runtime.CompilerServices.Unsafe";

        public void Initialize(IncrementalGeneratorInitializationContext context)
        {
            var components = context.SyntaxProvider.ForAttributeWithMetadataName(
                "MultiEngine.ComponentAttribute",
                static (node, _) => node is StructDeclarationSyntax,
                static (ctx, ct) => BuildComponent(ctx, ct, isEvent: false));
            context.RegisterSourceOutput(components, static (spc, output) => output.Emit(spc));

            var events = context.SyntaxProvider.ForAttributeWithMetadataName(
                "MultiEngine.EventAttribute",
                static (node, _) => node is StructDeclarationSyntax,
                static (ctx, ct) => BuildComponent(ctx, ct, isEvent: true));
            context.RegisterSourceOutput(events, static (spc, output) => output.Emit(spc));

            var serverRpcs = context.SyntaxProvider.ForAttributeWithMetadataName(
                "MultiEngine.ServerRpcAttribute",
                static (node, _) => node is RecordDeclarationSyntax,
                static (ctx, ct) => BuildMessage(ctx, ct, toServer: true));
            context.RegisterSourceOutput(serverRpcs, static (spc, output) => output.Emit(spc));

            var clientRpcs = context.SyntaxProvider.ForAttributeWithMetadataName(
                "MultiEngine.ClientRpcAttribute",
                static (node, _) => node is RecordDeclarationSyntax,
                static (ctx, ct) => BuildMessage(ctx, ct, toServer: false));
            context.RegisterSourceOutput(clientRpcs, static (spc, output) => output.Emit(spc));
        }

        // ------------------------------------------------------------------ diagnostics

        // (descriptions and the full list: Rules.cs)
        private static readonly DiagnosticDescriptor NotPartial = Rules.NotPartial;
        private static readonly DiagnosticDescriptor NestedOrGeneric = Rules.NestedOrGeneric;
        private static readonly DiagnosticDescriptor BadComponentField = Rules.BadComponentField;
        private static readonly DiagnosticDescriptor BadMessageParameter = Rules.BadMessageParameter;
        private static readonly DiagnosticDescriptor NoPrimaryConstructor = Rules.NoPrimaryConstructor;
        private static readonly DiagnosticDescriptor SyncOnEvent = Rules.SyncOnEvent;
        private static readonly DiagnosticDescriptor BadQuantize = Rules.BadQuantize;

        // ------------------------------------------------------------------ output

        private sealed class Output
        {
            public string HintName = "";
            public string Source = "";
            public readonly List<Diagnostic> Diagnostics = new List<Diagnostic>();
            public readonly List<Diagnostic> Warnings = new List<Diagnostic>();

            public void Emit(SourceProductionContext spc)
            {
                foreach (var d in Diagnostics) spc.ReportDiagnostic(d);
                foreach (var d in Warnings) spc.ReportDiagnostic(d);
                if (Diagnostics.Count == 0 && Source.Length > 0) spc.AddSource(HintName, Source);
            }
        }

        private static bool CheckDeclaration(TypeDeclarationSyntax syntax, INamedTypeSymbol symbol, Output output)
        {
            if (!syntax.Modifiers.Any(m => m.IsKind(SyntaxKind.PartialKeyword)))
            {
                output.Diagnostics.Add(Diagnostic.Create(NotPartial, syntax.Identifier.GetLocation(), symbol.Name));
                return false;
            }
            if (symbol.ContainingType != null || symbol.IsGenericType)
            {
                output.Diagnostics.Add(Diagnostic.Create(NestedOrGeneric, syntax.Identifier.GetLocation(), symbol.Name));
                return false;
            }
            return true;
        }

        private static string FullName(INamedTypeSymbol s) => s.ToDisplayString(SymbolDisplayFormat.FullyQualifiedFormat);

        private static string MetadataName(INamedTypeSymbol s) =>
            s.ToDisplayString(SymbolDisplayFormat.FullyQualifiedFormat).Replace("global::", "");

        private static void OpenNamespace(StringBuilder sb, INamedTypeSymbol s)
        {
            sb.AppendLine("// <auto-generated/> by MultiEngine.Generators");
            sb.AppendLine("#nullable enable");
            sb.AppendLine("#pragma warning disable");
            if (!s.ContainingNamespace.IsGlobalNamespace)
                sb.Append("namespace ").Append(s.ContainingNamespace.ToDisplayString()).AppendLine(";");
            sb.AppendLine();
        }

        private static string Float(float v) => v.ToString("R", CultureInfo.InvariantCulture) + "f";

        // ------------------------------------------------------------------ components

        /// <summary>[Component] and [Event] structs: both are unmanaged data described field by field.</summary>
        private static Output BuildComponent(GeneratorAttributeSyntaxContext ctx, CancellationToken ct, bool isEvent)
        {
            var output = new Output();
            var syntax = (StructDeclarationSyntax)ctx.TargetNode;
            var symbol = (INamedTypeSymbol)ctx.TargetSymbol;
            if (!CheckDeclaration(syntax, symbol, output)) return output;

            string componentName = MetadataName(symbol);
            var attr = ctx.Attributes.FirstOrDefault();
            if (attr != null && attr.ConstructorArguments.Length == 1 && attr.ConstructorArguments[0].Value is string explicitName &&
                explicitName.Length > 0)
                componentName = explicitName;

            string self = FullName(symbol);
            var entries = new List<string>();
            foreach (var field in symbol.GetMembers().OfType<IFieldSymbol>())
            {
                ct.ThrowIfCancellationRequested();
                if (field.IsStatic || field.IsConst || field.IsImplicitlyDeclared) continue;
                var location = field.Locations.FirstOrDefault();

                string? kind = FieldKindOf(field.Type);
                if (kind == null)
                {
                    output.Diagnostics.Add(Diagnostic.Create(BadComponentField, location, field.Name, field.Type.ToDisplayString()));
                    continue;
                }

                string mode = "None";
                byte quantBits = 0;
                float quantMin = 0, quantMax = 0;
                bool angle = false;
                foreach (var a in field.GetAttributes())
                {
                    string? attrName = a.AttributeClass?.ToDisplayString();
                    if (isEvent && (attrName == "MultiEngine.SyncAttribute" || attrName == "MultiEngine.QuantizeAttribute" || attrName == "MultiEngine.AngleAttribute"))
                    {
                        // Warnings do not stop generation (Output.Emit drops sources only on errors).
                        output.Warnings.Add(Diagnostic.Create(SyncOnEvent, location,
                            attrName == "MultiEngine.SyncAttribute" ? "Sync" : attrName == "MultiEngine.AngleAttribute" ? "Angle" : "Quantize", field.Name));
                        continue;
                    }
                    if (attrName == "MultiEngine.SyncAttribute")
                    {
                        int value = a.ConstructorArguments.Length > 0 && a.ConstructorArguments[0].Value is object v
                            ? System.Convert.ToInt32(v, CultureInfo.InvariantCulture)
                            : 1;
                        mode = value switch { 0 => "None", 2 => "Reliable", 3 => "OwnerOnly", _ => "Unreliable" };
                    }
                    else if (attrName == "MultiEngine.QuantizeAttribute" && a.ConstructorArguments.Length == 3)
                    {
                        quantMin = System.Convert.ToSingle(a.ConstructorArguments[0].Value, CultureInfo.InvariantCulture);
                        quantMax = System.Convert.ToSingle(a.ConstructorArguments[1].Value, CultureInfo.InvariantCulture);
                        int bits = System.Convert.ToInt32(a.ConstructorArguments[2].Value, CultureInfo.InvariantCulture);
                        bool floatLike = kind == "Vec3" || field.Type.SpecialType == SpecialType.System_Single;
                        if (!floatLike || bits < 1 || bits > 32 || !(quantMax > quantMin))
                        {
                            output.Diagnostics.Add(Diagnostic.Create(BadQuantize, location, field.Name));
                            continue;
                        }
                        quantBits = (byte)bits;
                    }
                    else if (attrName == "MultiEngine.AngleAttribute")
                    {
                        if (kind != "Vec3" && field.Type.SpecialType != SpecialType.System_Single)
                        {
                            output.Diagnostics.Add(Diagnostic.Create(BadQuantize, location, field.Name));
                            continue;
                        }
                        angle = true;
                    }
                }
                if (angle && quantBits == 0)
                {
                    quantMin = -(float)System.Math.PI;
                    quantMax = (float)System.Math.PI;
                    quantBits = 16;
                }

                string fieldType = field.Type.ToDisplayString(SymbolDisplayFormat.FullyQualifiedFormat);
                entries.Add(
                    $"            new {Ns}FieldLayout(\"{field.Name}\", " +
                    $"(uint){UnsafeCls}.ByteOffset(ref b, ref {UnsafeCls}.As<{fieldType}, byte>(ref {UnsafeCls}.AsRef(in s.{field.Name}))), " +
                    $"(uint){UnsafeCls}.SizeOf<{fieldType}>(), {Ns}FieldKind.{kind}, {Ns}SyncMode.{mode}, " +
                    $"{quantBits}, {Float(quantMin)}, {Float(quantMax)}" + (angle ? ", 1" : "") + "),");
            }
            if (entries.Count > 64)
                output.Diagnostics.Add(Diagnostic.Create(BadComponentField, syntax.Identifier.GetLocation(), "(more than 64 fields)", symbol.Name));
            if (output.Diagnostics.Count > 0) return output;

            var sb = new StringBuilder();
            OpenNamespace(sb, symbol);
            sb.Append(symbol.IsReadOnly ? "readonly " : "").Append("partial struct ").Append(symbol.Name)
              .Append(" : ").Append(Ns).AppendLine(isEvent ? "IEvent" : "IComponent");
            sb.AppendLine("{");
            sb.Append(isEvent ? "    public static string EventName => \"" : "    public static string ComponentName => \"")
              .Append(componentName).AppendLine("\";");
            sb.AppendLine();
            sb.Append("    public static ").Append(Ns).AppendLine("FieldLayout[] GetFieldLayout()");
            sb.AppendLine("    {");
            sb.Append("        var s = default(").Append(self).AppendLine(");");
            sb.Append("        ref byte b = ref ").Append(UnsafeCls).Append(".As<").Append(self).AppendLine(", byte>(ref s);");
            sb.Append("        return new ").Append(Ns).AppendLine("FieldLayout[]");
            sb.AppendLine("        {");
            foreach (var e in entries) sb.AppendLine(e);
            sb.AppendLine("        };");
            sb.AppendLine("    }");
            sb.AppendLine("}");

            output.HintName = MetadataName(symbol) + (isEvent ? ".Event.g.cs" : ".Component.g.cs");
            output.Source = sb.ToString();
            return output;
        }

        private static string? FieldKindOf(ITypeSymbol type)
        {
            if (type.TypeKind == TypeKind.Enum && type is INamedTypeSymbol e && e.EnumUnderlyingType != null)
                return IntegerKind(e.EnumUnderlyingType.SpecialType);
            switch (type.SpecialType)
            {
                case SpecialType.System_Boolean: return "Bool";
                case SpecialType.System_Single:
                case SpecialType.System_Double: return "Float";
                case SpecialType.System_Char: return "UInt";
            }
            string? integer = IntegerKind(type.SpecialType);
            if (integer != null) return integer;
            string display = type.ToDisplayString();
            if (display == "System.Numerics.Vector3" || display == "MultiEngine.WorldPosition") return "Vec3";
            if (display == "System.Numerics.Quaternion") return "Quat";
            if (display == "MultiEngine.EntityId") return "UInt";
            if (display == "MultiEngine.UiId") return "UInt";  // package me.ui: an element of a UI document
            if (display == "MultiEngine.AssetRef") return "Asset";
            if (display == "MultiEngine.Color32") return "UInt";  // packed 0xAABBGGRR, the same as a uint color in C++
            if (display == "MultiEngine.FixedString64") return "String";
            if (display == "MultiEngine.Curve") return "Curve";
            return type.IsUnmanagedType && !HasCurve(type) ? "Raw" : null;
        }

        /// <summary>A Curve is a number of this process: only the engine's own field kind carries its keys, a struct copied as bytes would not.</summary>
        private static bool HasCurve(ITypeSymbol type)
        {
            if (type.ToDisplayString() == "MultiEngine.Curve") return true;
            if (type.SpecialType != SpecialType.None || type.TypeKind != TypeKind.Struct) return false;
            foreach (var f in type.GetMembers().OfType<IFieldSymbol>())
                if (!f.IsStatic && !SymbolEqualityComparer.Default.Equals(f.Type, type) && HasCurve(f.Type)) return true;
            return false;
        }

        private static string? IntegerKind(SpecialType t)
        {
            switch (t)
            {
                case SpecialType.System_SByte:
                case SpecialType.System_Int16:
                case SpecialType.System_Int32:
                case SpecialType.System_Int64: return "Int";
                case SpecialType.System_Byte:
                case SpecialType.System_UInt16:
                case SpecialType.System_UInt32:
                case SpecialType.System_UInt64: return "UInt";
                default: return null;
            }
        }

        // ------------------------------------------------------------------ messages

        private static Output BuildMessage(GeneratorAttributeSyntaxContext ctx, CancellationToken ct, bool toServer)
        {
            var output = new Output();
            var syntax = (RecordDeclarationSyntax)ctx.TargetNode;
            var symbol = (INamedTypeSymbol)ctx.TargetSymbol;
            if (!CheckDeclaration(syntax, symbol, output)) return output;
            if (syntax.ParameterList == null || syntax.ParameterList.Parameters.Count == 0)
            {
                output.Diagnostics.Add(Diagnostic.Create(NoPrimaryConstructor, syntax.Identifier.GetLocation(), symbol.Name));
                return output;
            }

            bool reliable = true;
            var attr = ctx.Attributes.FirstOrDefault();
            if (attr != null)
                foreach (var named in attr.NamedArguments)
                    if (named.Key == "Reliable" && named.Value.Value is bool r) reliable = r;

            var writes = new StringBuilder();
            var reads = new StringBuilder();
            var args = new List<string>();
            int index = 0;
            foreach (var p in syntax.ParameterList.Parameters)
            {
                ct.ThrowIfCancellationRequested();
                var parameter = ctx.SemanticModel.GetDeclaredSymbol(p, ct) as IParameterSymbol;
                if (parameter == null) continue;
                string local = "p" + index++;
                if (!EmitParameter(parameter.Type, "this." + parameter.Name, local, writes, reads, "        "))
                {
                    output.Diagnostics.Add(Diagnostic.Create(BadMessageParameter, p.GetLocation(), parameter.Name, parameter.Type.ToDisplayString()));
                    continue;
                }
                args.Add(local);
            }
            if (output.Diagnostics.Count > 0) return output;

            string name = MetadataName(symbol);
            string self = FullName(symbol);
            bool isStruct = syntax.ClassOrStructKeyword.IsKind(SyntaxKind.StructKeyword);

            var sb = new StringBuilder();
            OpenNamespace(sb, symbol);
            sb.Append("partial record ").Append(isStruct ? "struct " : "").Append(symbol.Name)
              .Append(" : ").Append(Ns).Append("IRpcMessage<").Append(self).AppendLine(">");
            sb.AppendLine("{");
            sb.Append("    public static uint RpcId => 0x").Append(Fnv1a32(name).ToString("X8", CultureInfo.InvariantCulture)).AppendLine("u;");
            sb.Append("    public static string RpcName => \"").Append(name).AppendLine("\";");
            sb.Append("    public static ").Append(Ns).Append("RpcDirection RpcDirection => ").Append(Ns)
              .Append(toServer ? "RpcDirection.ToServer" : "RpcDirection.ToClient").AppendLine(";");
            sb.Append("    public static bool RpcReliable => ").Append(reliable ? "true" : "false").AppendLine(";");
            sb.AppendLine();
            sb.Append("    public void Write(ref ").Append(Ns).AppendLine("NetWriter w)");
            sb.AppendLine("    {");
            sb.Append(writes);
            sb.AppendLine("    }");
            sb.AppendLine();
            sb.Append("    public static ").Append(self).Append(" Read(ref ").Append(Ns).AppendLine("NetReader r)");
            sb.AppendLine("    {");
            sb.Append(reads);
            sb.Append("        return new ").Append(self).Append("(").Append(string.Join(", ", args)).AppendLine(");");
            sb.AppendLine("    }");
            sb.AppendLine("}");

            output.HintName = name + ".Rpc.g.cs";
            output.Source = sb.ToString();
            return output;
        }

        /// <summary>Appends write/read code for one value. Returns false if the type is unsupported.</summary>
        private static bool EmitParameter(ITypeSymbol type, string value, string local, StringBuilder w, StringBuilder r, string indent)
        {
            if (type is IArrayTypeSymbol array && array.Rank == 1)
            {
                string elementType = array.ElementType.ToDisplayString(SymbolDisplayFormat.FullyQualifiedFormat);
                var ew = new StringBuilder();
                var er = new StringBuilder();
                if (!EmitScalar(array.ElementType, "__item", local + "_item", ew, er, out _)) return false;
                w.Append(indent).Append("w.WriteLength(").Append(value).AppendLine("?.Length ?? 0);");
                w.Append(indent).Append("if (").Append(value).Append(" != null) foreach (var __item in ").Append(value).AppendLine(")");
                w.Append(indent).Append("    ").Append(ew.ToString().Trim()).AppendLine();
                r.Append(indent).Append("var ").Append(local).Append(" = new ").Append(elementType).AppendLine("[r.ReadLength()];");
                r.Append(indent).Append("for (int __i = 0; __i < ").Append(local).AppendLine(".Length; __i++)");
                r.Append(indent).Append("    ").Append(local).Append("[__i] = ").Append(er.ToString().Trim()).AppendLine(";");
                return true;
            }

            var sw = new StringBuilder();
            var sr = new StringBuilder();
            if (!EmitScalar(type, value, local, sw, sr, out _)) return false;
            w.Append(indent).Append(sw.ToString().Trim()).AppendLine();
            r.Append(indent).Append("var ").Append(local).Append(" = ").Append(sr.ToString().Trim()).AppendLine(";");
            return true;
        }

        /// <summary>Single value: write statement into w, read expression into r.</summary>
        private static bool EmitScalar(ITypeSymbol type, string value, string local, StringBuilder w, StringBuilder r, out string typeName)
        {
            typeName = type.ToDisplayString(SymbolDisplayFormat.FullyQualifiedFormat);

            if (type.TypeKind == TypeKind.Enum && type is INamedTypeSymbol e && e.EnumUnderlyingType != null)
            {
                string? m = PrimitiveMethod(e.EnumUnderlyingType.SpecialType);
                if (m == null) return false;
                string underlying = e.EnumUnderlyingType.ToDisplayString(SymbolDisplayFormat.FullyQualifiedFormat);
                w.Append("w.Write").Append(m).Append("((").Append(underlying).Append(")").Append(value).Append(");");
                r.Append("(").Append(typeName).Append(")r.Read").Append(m).Append("()");
                return true;
            }

            string? method = PrimitiveMethod(type.SpecialType);
            if (method == null)
            {
                string display = type.ToDisplayString();
                if (type.SpecialType == SpecialType.System_String || display == "string?") method = "String";
                else if (display == "System.Numerics.Vector3") method = "Vector3";
                else if (display == "MultiEngine.EntityId") method = "Entity";
                else if (display == "MultiEngine.AssetRef") method = "Asset";
            }
            if (method != null)
            {
                w.Append("w.Write").Append(method).Append("(").Append(value).Append(");");
                r.Append("r.Read").Append(method).Append("()");
                return true;
            }
            if (type.ToDisplayString() == "MultiEngine.FixedString64")
            {
                w.Append("w.WriteString(").Append(value).Append(".ToString());");
                r.Append("new global::MultiEngine.FixedString64(r.ReadString())");
                return true;
            }
            if (type.SpecialType == SpecialType.System_Char)
            {
                w.Append("w.WriteUInt16((ushort)").Append(value).Append(");");
                r.Append("(char)r.ReadUInt16()");
                return true;
            }
            if (type.IsValueType && type.IsUnmanagedType && !HasCurve(type))
            {
                w.Append("w.WriteUnmanaged<").Append(typeName).Append(">(").Append(value).Append(");");
                r.Append("r.ReadUnmanaged<").Append(typeName).Append(">()");
                return true;
            }
            return false;
        }

        private static string? PrimitiveMethod(SpecialType t)
        {
            switch (t)
            {
                case SpecialType.System_Boolean: return "Bool";
                case SpecialType.System_Byte: return "Byte";
                case SpecialType.System_SByte: return "SByte";
                case SpecialType.System_Int16: return "Int16";
                case SpecialType.System_UInt16: return "UInt16";
                case SpecialType.System_Int32: return "Int32";
                case SpecialType.System_UInt32: return "UInt32";
                case SpecialType.System_Int64: return "Int64";
                case SpecialType.System_UInt64: return "UInt64";
                case SpecialType.System_Single: return "Single";
                case SpecialType.System_Double: return "Double";
                case SpecialType.System_String: return "String";
                default: return null;
            }
        }

        /// <summary>Must match me::fnv1a32 in C++ (over UTF-8 bytes).</summary>
        private static uint Fnv1a32(string text)
        {
            uint hash = 2166136261u;
            foreach (byte b in Encoding.UTF8.GetBytes(text))
            {
                hash ^= b;
                hash *= 16777619u;
            }
            return hash;
        }
    }
}
