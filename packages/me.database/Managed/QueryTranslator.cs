using System.Collections;
using System.Linq.Expressions;
using System.Reflection;

namespace MultiEngine.Data;

/// <summary>
/// Turns the lambdas of <see cref="DbQuery{T}"/> into SQL. Members of the record are read from
/// their own column when they are the key or [Indexed], otherwise from the record's JSON; every
/// value from C# becomes a parameter (never text in the SQL).
/// </summary>
internal sealed class QueryTranslator
{
    private readonly SqlDialect _dialect;
    private readonly RecordBinding _binding;
    private readonly List<object?> _parameters;

    public QueryTranslator(SqlDialect dialect, RecordBinding binding, List<object?> parameters)
    {
        _dialect = dialect;
        _binding = binding;
        _parameters = parameters;
    }

    private sealed record Operand(string Sql, ColumnKind Kind, Type ClrType)
    {
        /// <summary>Set for members read from the JSON (null checks differ from columns).</summary>
        public List<string>? Path { get; init; }
    }

    public string Where(LambdaExpression predicate) => Condition(predicate.Body, predicate.Parameters[0]);

    public string OrderBy(LambdaExpression selector)
    {
        var body = StripConvert(selector.Body);
        if (TryMember(body, selector.Parameters[0], out var operand)) return operand.Sql;
        throw Unsupported(selector.Body, "OrderBy takes a member of the record, e.g. p => p.Level or p => p.Stats.Strength");
    }

    private string Condition(Expression e, ParameterExpression p)
    {
        switch (e)
        {
            case BinaryExpression { NodeType: ExpressionType.AndAlso } b:
                return $"({Condition(b.Left, p)} AND {Condition(b.Right, p)})";
            case BinaryExpression { NodeType: ExpressionType.OrElse } b:
                return $"({Condition(b.Left, p)} OR {Condition(b.Right, p)})";
            case UnaryExpression { NodeType: ExpressionType.Not } u:
                return Negate(Condition(u.Operand, p));
            case BinaryExpression b when Comparison(b.NodeType) is { } op:
                return Compare(b, op, p);
            case MethodCallExpression call:
                return Method(call, p);
            case MemberExpression m when m.Member.Name == "HasValue" && m.Expression != null && Nullable.GetUnderlyingType(m.Expression.Type) != null:
                return Negate(IsNull(m.Expression, p));
            case ConstantExpression { Value: bool constant }:
                return constant ? "(1 = 1)" : "(1 = 0)";
        }
        if (e.Type == typeof(bool) && TryMember(e, p, out var member))
            return $"({member.Sql} = {Parameter(true)})";
        if (e.Type == typeof(bool) && !References(e, p))
            return (bool)Evaluate(e)! ? "(1 = 1)" : "(1 = 0)";
        throw Unsupported(e);
    }

    private static string? Comparison(ExpressionType type) => type switch
    {
        ExpressionType.Equal => "=",
        ExpressionType.NotEqual => "<>",
        ExpressionType.LessThan => "<",
        ExpressionType.LessThanOrEqual => "<=",
        ExpressionType.GreaterThan => ">",
        ExpressionType.GreaterThanOrEqual => ">=",
        _ => null,
    };

    private static bool Holds(int comparison, string op) => op switch { "<" => comparison < 0, "<=" => comparison <= 0, ">" => comparison > 0, _ => comparison >= 0 };

    // The text a condition compares: in lower case on both sides when the call says "ignore the case".
    private static (Operand Member, string? Text) Cased(MethodCallExpression call, Operand member, string? text)
    {
        var argument = call.Arguments.FirstOrDefault(a => a.Type == typeof(StringComparison));
        if (argument is null || Evaluate(argument) is not (StringComparison.OrdinalIgnoreCase or StringComparison.InvariantCultureIgnoreCase or StringComparison.CurrentCultureIgnoreCase))
            return (member, text);
        return (member with { Sql = $"LOWER({member.Sql})" }, text?.ToLowerInvariant());
    }

    private static string Flip(string op) => op switch { "<" => ">", "<=" => ">=", ">" => "<", ">=" => "<=", _ => op };

    private string Compare(BinaryExpression b, string op, ParameterExpression p)
    {
        // string.Compare(a, b) > 0 and a.CompareTo(b) < 0
        if (b.Left is MethodCallExpression { Method.Name: "Compare" or "CompareTo" } cmp && b.Right is ConstantExpression { Value: 0 })
        {
            var (a, c) = cmp.Method.IsStatic ? (cmp.Arguments[0], cmp.Arguments[1]) : (cmp.Object!, cmp.Arguments[0]);
            return Compare(Expression.MakeBinary(b.NodeType, a, c, false, null), op, p);
        }
        bool leftMember = TryMember(StripConvert(b.Left), p, out var left);
        bool rightMember = TryMember(StripConvert(b.Right), p, out var right);
        if (leftMember && rightMember)
        {
            if (op is not ("=" or "<>")) return $"({left!.Sql} {op} {right!.Sql})";
            string same = $"({left!.Sql} = {right!.Sql} OR ({IsNull(left)} AND {IsNull(right)}))";
            return op == "=" ? same : Negate(same);
        }
        if (!leftMember && !rightMember)
        {
            if (References(b, p)) throw Unsupported(b);
            return (bool)Evaluate(b)! ? "(1 = 1)" : "(1 = 0)";
        }
        var member = leftMember ? left! : right!;
        var other = leftMember ? b.Right : b.Left;
        if (!leftMember) op = Flip(op);
        if (References(other, p)) throw Unsupported(b);
        object? value = Evaluate(other);
        if (value is null)
        {
            if (op == "=") return IsNull(member);
            if (op == "<>") return Negate(IsNull(member));
            throw Unsupported(b, "only == and != can compare with null");
        }
        // enums compared after a cast to int (how C# compiles enum ==): back to the enum, saved by name
        var memberType = Nullable.GetUnderlyingType(member.ClrType) ?? member.ClrType;
        if (memberType.IsEnum && value.GetType() != memberType) value = Enum.ToObject(memberType, value);
        if (memberType == typeof(char) && value is int code) value = (char)code;
        if (memberType.IsEnum && op is not ("=" or "<>"))
        {
            // saved by name: the order of the names is not that of the values
            var names = Enum.GetValues(memberType).Cast<object>().Where(v => Holds(((IComparable)v).CompareTo(value), op)).Distinct()
                .Select(v => Parameter(RecordBinding.ColumnValue(v, member.Kind))).ToList();
            return names.Count == 0 ? "(1 = 0)" : $"({member.Sql} IN ({string.Join(", ", names)}))";
        }
        if (op == "<>") return $"({member.Sql} <> {Parameter(RecordBinding.ColumnValue(value, member.Kind))} OR {IsNull(member)})";
        return $"({member.Sql} {op} {Parameter(RecordBinding.ColumnValue(value, member.Kind))})";
    }

    private string Method(MethodCallExpression call, ParameterExpression p)
    {
        var method = call.Method;
        // member.StartsWith("x") / EndsWith / Contains on strings
        if (method.DeclaringType == typeof(string) && call.Object != null && call.Arguments.Count >= 1 &&
            method.Name is "StartsWith" or "EndsWith" or "Contains" && call.Arguments[0].Type == typeof(string))
        {
            if (!TryMember(call.Object, p, out var target) || References(call.Arguments[0], p)) throw Unsupported(call);
            (target, string? cased) = Cased(call, target, (string?)Evaluate(call.Arguments[0]));
            string text = cased ?? "";
            string escaped = text.Replace("!", "!!").Replace("%", "!%").Replace("_", "!_");
            string pattern = method.Name switch { "StartsWith" => escaped + "%", "EndsWith" => "%" + escaped, _ => "%" + escaped + "%" };
            return $"({target.Sql} LIKE {Parameter(pattern)} ESCAPE '!')";
        }
        if (method.DeclaringType == typeof(string) && method.Name == "IsNullOrEmpty" && call.Arguments.Count == 1)
        {
            if (!TryMember(call.Arguments[0], p, out var target)) throw Unsupported(call);
            return $"({IsNull(target)} OR {target.Sql} = {Parameter("")})";
        }
        // list.Contains(p.Member), Enumerable.Contains(array, p.Member)
        if (method.Name == "Contains")
        {
            Expression? collection = null, item = null;
            if (method.IsStatic && call.Arguments.Count == 2) (collection, item) = (call.Arguments[0], call.Arguments[1]);
            else if (!method.IsStatic && call.Arguments.Count == 1) (collection, item) = (call.Object, call.Arguments[0]);
            if (collection != null) collection = StripSpanConversion(collection);
            if (collection != null && item != null && !References(collection, p) && TryMember(StripConvert(item), p, out var target))
            {
                var values = ((IEnumerable?)Evaluate(collection))?.Cast<object?>().ToList() ?? new List<object?>();
                bool orNull = values.RemoveAll(v => v is null) > 0;  // (NULL IN (NULL) is not true)
                if (values.Count == 0) return orNull ? IsNull(target) : "(1 = 0)";
                var memberType = Nullable.GetUnderlyingType(target.ClrType) ?? target.ClrType;
                var names = values.Select(v =>
                    Parameter(RecordBinding.ColumnValue(memberType.IsEnum && v!.GetType() != memberType ? Enum.ToObject(memberType, v) : v, target.Kind)));
                string among = $"({target.Sql} IN ({string.Join(", ", names)}))";
                return orNull ? $"({among} OR {IsNull(target)})" : among;
            }
        }
        // p.Name.Equals("x", StringComparison.OrdinalIgnoreCase), string.Equals(p.Name, "x", ...)
        if (method.Name == "Equals" && method.DeclaringType == typeof(string) && call.Arguments.Count > 1 && call.Arguments[^1].Type == typeof(StringComparison))
        {
            var (a, c) = method.IsStatic ? (call.Arguments[0], call.Arguments[1]) : (call.Object!, call.Arguments[0]);
            if (!TryMember(a, p, out var target)) (a, c) = (c, a);
            if ((target is null && !TryMember(a, p, out target)) || References(c, p)) throw Unsupported(call);
            (target, string? text) = Cased(call, target, (string?)Evaluate(c));
            return text is null ? IsNull(target) : $"({target.Sql} = {Parameter(text)})";
        }
        if (method.Name == "Equals" && call.Arguments.Count == (method.IsStatic ? 2 : 1))
        {
            var (a, c) = method.IsStatic ? (call.Arguments[0], call.Arguments[1]) : (call.Object!, call.Arguments[0]);
            return Compare(Expression.Equal(a, c), "=", p);
        }
        if (call.Type == typeof(bool) && !References(call, p)) return (bool)Evaluate(call)! ? "(1 = 1)" : "(1 = 0)";
        throw Unsupported(call);
    }

    /// <summary>A member of the record (p.Level, p.Stats.Strength, p.Name.ToLower()) as SQL.</summary>
    private bool TryMember(Expression e, ParameterExpression p, out Operand operand)
    {
        operand = null!;
        if (e is MethodCallExpression { Method.Name: "ToLower" or "ToUpper" or "ToLowerInvariant" or "ToUpperInvariant", Object: { } inner } call &&
            call.Method.DeclaringType == typeof(string) && call.Arguments.Count == 0 && TryMember(inner, p, out var text))
        {
            operand = text with { Sql = (call.Method.Name.StartsWith("ToLower", StringComparison.Ordinal) ? "LOWER(" : "UPPER(") + text.Sql + ")" };
            return true;
        }
        var path = new List<string>();
        var type = e.Type;
        var current = e;
        while (current is MemberExpression m)
        {
            // p.Items.Count, p.Name.Length: members of collections and strings are not JSON members
            if (m.Expression != null && m.Expression.Type != typeof(object) &&
                (m.Expression.Type == typeof(string) || typeof(IEnumerable).IsAssignableFrom(m.Expression.Type)))
                return false;
            // p.Level.Value (nullable) is p.Level
            if (!(m.Member.Name == "Value" && m.Expression != null && Nullable.GetUnderlyingType(m.Expression.Type) != null))
                path.Add(m.Member.Name);
            current = m.Expression;
        }
        if (current != p || path.Count == 0) return false;
        path.Reverse();
        if (path.Count == 1)
        {
            if (path[0] == _binding.Key.Name)
            {
                operand = new Operand(_dialect.Quote(_binding.Schema.KeyColumn), _binding.Schema.KeyKind, type);
                return true;
            }
            var index = Array.FindIndex(_binding.Indexed, i => i.Name == path[0]);
            if (index >= 0)
            {
                operand = new Operand(_dialect.Quote(_binding.Schema.Indexes[index].Column), _binding.Schema.Indexes[index].Kind, type);
                return true;
            }
        }
        var kind = RecordBinding.KindOf(type);
        operand = new Operand(_dialect.JsonValue(path, kind), kind, type) { Path = path };
        return true;
    }

    private string IsNull(Expression e, ParameterExpression p) =>
        TryMember(e, p, out var member) ? IsNull(member) : throw Unsupported(e);

    private string IsNull(Operand member) =>
        member.Path is { } path ? $"({_dialect.JsonIsNull(path)})" : $"({member.Sql} IS NULL)";

    // In SQL a comparison with NULL is neither true nor false, and neither is its opposite: as in C#, what is not true is false.
    private static string Negate(string condition) => $"(NOT COALESCE({condition}, FALSE))";

    private string Parameter(object? value)
    {
        _parameters.Add(value);
        return "@p" + (_parameters.Count - 1);
    }

    private static Expression StripConvert(Expression e)
    {
        while (e is UnaryExpression { NodeType: ExpressionType.Convert or ExpressionType.ConvertChecked } u) e = u.Operand;
        return e;
    }

    private static bool References(Expression e, ParameterExpression p)
    {
        var finder = new ParameterFinder(p);
        finder.Visit(e);
        return finder.Found;
    }

    // C# 14 (the .NET 10 SDK with LangVersion latest) binds array.Contains(x) to MemoryExtensions.Contains(ReadOnlySpan<T>, T):
    // the array arrives wrapped in its implicit conversion to a span, which can't be evaluated (a span can't be boxed).
    private static Expression StripSpanConversion(Expression e)
    {
        static bool IsSpan(Type t) => t.IsGenericType && (t.GetGenericTypeDefinition() == typeof(ReadOnlySpan<>) || t.GetGenericTypeDefinition() == typeof(Span<>));
        while (true)
        {
            if (e is MethodCallExpression { Method.Name: "op_Implicit", Arguments.Count: 1 } call && IsSpan(call.Type)) e = call.Arguments[0];
            else if (e is UnaryExpression { NodeType: ExpressionType.Convert } convert && IsSpan(convert.Type)) e = convert.Operand;
            else return e;
        }
    }

    private static object? Evaluate(Expression e)
    {
        if (e is ConstantExpression c) return c.Value;
        // captured variable: closure.field
        if (e is MemberExpression { Expression: ConstantExpression closure, Member: FieldInfo field }) return field.GetValue(closure.Value);
        return Expression.Lambda<Func<object?>>(Expression.Convert(e, typeof(object))).Compile(preferInterpretation: true)();
    }

    private static NotSupportedException Unsupported(Expression e, string? hint = null) => new(
        $"Db.Query: '{e}' cannot be turned into SQL. " +
        (hint ?? "Use comparisons (== != < <= > >=), && || !, string StartsWith / EndsWith / Contains / ToLower / ToUpper, " +
                 "string.IsNullOrEmpty and list.Contains(p.Member) on members of the record; filter the rest in C# after ToListAsync()."));

    private sealed class ParameterFinder : ExpressionVisitor
    {
        private readonly ParameterExpression _p;
        public bool Found;
        public ParameterFinder(ParameterExpression p) { _p = p; }
        protected override Expression VisitParameter(ParameterExpression node)
        {
            if (node == _p) Found = true;
            return node;
        }
    }
}
