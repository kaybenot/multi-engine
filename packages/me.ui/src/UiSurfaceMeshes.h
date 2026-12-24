#pragma once
// The triangles of the meshes that show UI textures (UiRender.cpp) and of those that may stand in front of them
// (UiOcclusion.cpp), kept from frame to frame.
#include <cstdint>
#include <map>
#include <memory>
#include <utility>
#include <vector>

#include "me/assets/AssetManager.h"
#include "me/assets/Mesh.h"
#include "me/ui/UiSurface.h"

namespace me::ui {

class SurfaceMeshes {
public:
    static SurfaceMeshes& instance();

    // The parts (indices of MeshData::submeshes; empty: all of the mesh) of a model's mesh. Null while it is read;
    // `now`: read before this returns, for a finger that needs the answer in the frame it comes down.
    std::shared_ptr<const UiSurfaceMesh> get(uint64_t asset, const std::vector<uint32_t>& parts, bool now = false);
    // Once per drawn world: drops what nobody asked for in a while.
    void trim();

private:
    struct Entry {
        AssetRef<MeshData> file;
        uint64_t version = 0;
        std::shared_ptr<const UiSurfaceMesh> mesh;
        uint64_t used = 0;
        bool generated = false;  // made from its id, not read from a file
    };
    std::map<std::pair<uint64_t, std::vector<uint32_t>>, Entry> entries_;
    uint64_t clock_ = 0;
};

}  // namespace me::ui
