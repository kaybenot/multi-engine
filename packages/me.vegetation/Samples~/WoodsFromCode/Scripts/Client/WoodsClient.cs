using System.Collections.Generic;
using MultiEngine;

namespace Samples.WoodsFromCode;

// Woods from Code - the client: the ground, the trees and the grass of every piece the server has sent. When a piece goes, its
// plants go with the entity; only the ground's mesh has to be removed.
public sealed class WoodsClient : ClientSystem
{
    readonly Dictionary<EntityId, string> _made = new();
    readonly List<EntityId> _gone = new();
    readonly GrassLook _grass = new() { ColorA = new Color32(70, 104, 38), ColorB = new Color32(124, 138, 58), Height = 0.45f };
    PlantModel? _fir;

    public override void OnTick(float dt)
    {
        _fir ??= new PlantModel(RuntimeMeshes.Set(Woods.TreeName, Woods.Fir())) { Name = "Fir", CollisionRadius = Woods.TrunkRadius, CollisionHeight = 8 };
        foreach (var e in World.Query<WoodsPiece>())
        {
            if (_made.ContainsKey(e)) continue;
            var piece = World.Get<WoodsPiece>(e);
            _made[e] = Woods.GroundName(piece);
            RuntimeMeshes.Set(_made[e], Woods.Ground(piece));  // the entity's Model names it already: the server sent that
            Plants.Place(e, _fir, Woods.Trees(piece));
            Plants.PlaceGrass(e, _grass, Woods.Meadow(piece));
        }
        foreach (var (e, _) in _made)
            if (!World.IsAlive(e)) _gone.Add(e);
        foreach (var e in _gone)
        {
            RuntimeMeshes.Remove(_made[e]);
            _made.Remove(e);
        }
        _gone.Clear();
    }
}
