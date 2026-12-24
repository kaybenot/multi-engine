#pragma once
// Assets that stand for another one while a game runs: the changed copy of a terrain has an id of its own, so that
// everything that caches by id tells the two apart. What is written to files (saved games) names the original.
#include <cstdint>

#include "me/core/Export.h"

namespace me {

ME_EXPORT void setAssetAlias(uint64_t alias, uint64_t original);
ME_EXPORT void removeAssetAlias(uint64_t alias);
// The asset an alias stands for; any other id is its own original. Any thread, cheap while there are no aliases.
ME_EXPORT uint64_t originalAsset(uint64_t id);

}  // namespace me
