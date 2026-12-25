using System.Collections.Generic;
using MultiEngine;

namespace Samples.GroundFromCode;

// Ground from Code - the client: makes the mesh of every piece it sees, and removes those no piece shows any more.
public sealed class GroundFromCodeClient : ClientSystem
{
    readonly HashSet<GroundPieceKey> _made = new();
    readonly HashSet<GroundPieceKey> _seen = new();

    readonly record struct GroundPieceKey(int Seed, int X, int Z);

    public override void OnTick(float dt)
    {
        _seen.Clear();
        foreach (var e in World.Query<GroundPiece>())
        {
            var piece = World.Get<GroundPiece>(e);
            var key = new GroundPieceKey(piece.Seed, piece.X, piece.Z);
            _seen.Add(key);
            if (_made.Add(key)) Ground.Make(piece);  // the entity's Model names it already: the server sent that
        }
        _made.RemoveWhere(key =>
        {
            if (_seen.Contains(key)) return false;
            RuntimeMeshes.Remove(Ground.Name(new GroundPiece { Seed = key.Seed, X = key.X, Z = key.Z }));
            return true;
        });
    }
}
