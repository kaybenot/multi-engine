using System.Collections.Immutable;
using System.Linq;
using Microsoft.CodeAnalysis;
using Microsoft.CodeAnalysis.Diagnostics;

namespace MultiEngine.Generators
{
    /// <summary>
    /// Hides advice of other analyzers that is wrong for [Handler] methods: they are found and
    /// called by the engine through reflection, so they must stay instance methods (CA1822 "mark
    /// as static") and are not unused even when private (IDE0051, IDE0060 for the sender parameter).
    /// </summary>
    [DiagnosticAnalyzer(LanguageNames.CSharp)]
    public sealed class HandlerSuppressor : DiagnosticSuppressor
    {
        private static readonly SuppressionDescriptor MarkStatic = new SuppressionDescriptor(
            "MESP001", "CA1822", "[Handler] methods are called by the engine on the system instance and must not be static.");
        private static readonly SuppressionDescriptor Unused = new SuppressionDescriptor(
            "MESP002", "IDE0051", "[Handler] methods are called by the engine through reflection.");
        private static readonly SuppressionDescriptor UnusedParameter = new SuppressionDescriptor(
            "MESP003", "IDE0060", "Handler parameters are dictated by the engine (e.g. the sending Player).");

        public override ImmutableArray<SuppressionDescriptor> SupportedSuppressions { get; } = ImmutableArray.Create(MarkStatic, Unused, UnusedParameter);

        public override void ReportSuppressions(SuppressionAnalysisContext context)
        {
            var handler = context.Compilation.GetTypeByMetadataName("MultiEngine.HandlerAttribute");
            if (handler == null) return;
            foreach (var diagnostic in context.ReportedDiagnostics)
            {
                var tree = diagnostic.Location.SourceTree;
                if (tree == null) continue;
                var model = context.GetSemanticModel(tree);
                var node = tree.GetRoot(context.CancellationToken).FindNode(diagnostic.Location.SourceSpan);
                ISymbol? symbol = null;
                for (var n = node; n != null && symbol == null; n = n.Parent)
                    symbol = model.GetDeclaredSymbol(n, context.CancellationToken);
                var method = symbol as IMethodSymbol ?? (symbol as IParameterSymbol)?.ContainingSymbol as IMethodSymbol;
                if (method == null || !method.GetAttributes().Any(a => SymbolEqualityComparer.Default.Equals(a.AttributeClass, handler))) continue;
                var suppression = diagnostic.Id switch
                {
                    "CA1822" => MarkStatic,
                    "IDE0051" => Unused,
                    "IDE0060" => UnusedParameter,
                    _ => null,
                };
                if (suppression != null) context.ReportSuppression(Suppression.Create(suppression, diagnostic));
            }
        }
    }
}
