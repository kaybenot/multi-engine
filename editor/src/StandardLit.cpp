#include "me/editor/StandardLit.h"

#include <filesystem>
#include <fstream>

#include <nlohmann/json.hpp>

#include "me/assets/AssetDatabase.h"
#include "me/assets/Scene.h"
#include "me/editor/Platform.h"

namespace me::editor {
namespace fs = std::filesystem;

namespace {
const char* standardLitGraph() {
    return R"json({
 "version": 1,
 "settings": {
  "model": "lit",
  "transparent": false,
  "blend": "alpha",
  "cull": "back",
  "depthWrite": "auto",
  "depthTest": "lessEqual",
  "alphaClip": false,
  "normalSpace": "tangent",
  "queue": 0
 },
 "properties": [
  {
   "id": "5a0000a1",
   "name": "Base Map",
   "reference": "_BaseMap",
   "type": "texture2d",
   "value": [
    0,
    0,
    0,
    0
   ],
   "hdr": false,
   "slider": false,
   "min": 0.0,
   "max": 1.0,
   "exposed": true,
   "texture": "0000000000000000",
   "default": "white",
   "filter": "trilinear",
   "wrap": "repeat"
  },
  {
   "id": "5a0000a2",
   "name": "Base Color",
   "reference": "_BaseColor",
   "type": "color",
   "value": [
    1,
    1,
    1,
    1
   ],
   "hdr": false,
   "slider": false,
   "min": 0.0,
   "max": 1.0,
   "exposed": true
  },
  {
   "id": "5a0000a3",
   "name": "Normal Map",
   "reference": "_NormalMap",
   "type": "texture2d",
   "value": [
    0,
    0,
    0,
    0
   ],
   "hdr": false,
   "slider": false,
   "min": 0.0,
   "max": 1.0,
   "exposed": true,
   "texture": "0000000000000000",
   "default": "normal",
   "filter": "trilinear",
   "wrap": "repeat"
  },
  {
   "id": "5a0000a4",
   "name": "Metallic",
   "reference": "_Metallic",
   "type": "float",
   "value": [
    0,
    0,
    0,
    0
   ],
   "hdr": false,
   "slider": true,
   "min": 0.0,
   "max": 1.0,
   "exposed": true
  },
  {
   "id": "5a0000a5",
   "name": "Smoothness",
   "reference": "_Smoothness",
   "type": "float",
   "value": [
    0.3,
    0,
    0,
    0
   ],
   "hdr": false,
   "slider": true,
   "min": 0.0,
   "max": 1.0,
   "exposed": true
  },
  {
   "id": "5a0000a6",
   "name": "Emission",
   "reference": "_EmissionColor",
   "type": "color",
   "value": [
    0,
    0,
    0,
    1
   ],
   "hdr": true,
   "slider": false,
   "min": 0.0,
   "max": 1.0,
   "exposed": true
  }
 ],
 "nodes": [
  {
   "id": 1,
   "type": "master.vertex",
   "pos": [
    700,
    -200
   ]
  },
  {
   "id": 2,
   "type": "master.fragment",
   "pos": [
    700,
    0
   ]
  },
  {
   "id": 3,
   "type": "property",
   "pos": [
    -400,
    -60
   ],
   "options": {
    "Property": "5a0000a1"
   }
  },
  {
   "id": 4,
   "type": "texture.sample",
   "pos": [
    -200,
    -60
   ],
   "options": {
    "Type": 0,
    "Default": 0,
    "Filter": 2,
    "Wrap": 0
   }
  },
  {
   "id": 5,
   "type": "property",
   "pos": [
    -200,
    120
   ],
   "options": {
    "Property": "5a0000a2"
   }
  },
  {
   "id": 6,
   "type": "math.multiply",
   "pos": [
    40,
    0
   ]
  },
  {
   "id": 7,
   "type": "input.vertexcolor",
   "pos": [
    40,
    140
   ]
  },
  {
   "id": 8,
   "type": "math.multiply",
   "pos": [
    220,
    40
   ]
  },
  {
   "id": 9,
   "type": "input.object",
   "pos": [
    220,
    180
   ]
  },
  {
   "id": 10,
   "type": "math.multiply",
   "pos": [
    400,
    60
   ]
  },
  {
   "id": 11,
   "type": "channel.split",
   "pos": [
    540,
    160
   ]
  },
  {
   "id": 12,
   "type": "property",
   "pos": [
    -400,
    260
   ],
   "options": {
    "Property": "5a0000a3"
   }
  },
  {
   "id": 13,
   "type": "texture.sample",
   "pos": [
    -200,
    260
   ],
   "options": {
    "Type": 1,
    "Default": 3,
    "Filter": 2,
    "Wrap": 0
   }
  },
  {
   "id": 14,
   "type": "property",
   "pos": [
    400,
    320
   ],
   "options": {
    "Property": "5a0000a4"
   }
  },
  {
   "id": 15,
   "type": "property",
   "pos": [
    400,
    380
   ],
   "options": {
    "Property": "5a0000a5"
   }
  },
  {
   "id": 16,
   "type": "property",
   "pos": [
    400,
    440
   ],
   "options": {
    "Property": "5a0000a6"
   }
  }
 ],
 "links": [
  [
   3,
   0,
   4,
   0
  ],
  [
   4,
   0,
   6,
   0
  ],
  [
   5,
   0,
   6,
   1
  ],
  [
   6,
   0,
   8,
   0
  ],
  [
   7,
   0,
   8,
   1
  ],
  [
   8,
   0,
   10,
   0
  ],
  [
   9,
   3,
   10,
   1
  ],
  [
   10,
   0,
   2,
   0
  ],
  [
   10,
   0,
   11,
   0
  ],
  [
   11,
   3,
   2,
   6
  ],
  [
   12,
   0,
   13,
   0
  ],
  [
   13,
   5,
   2,
   1
  ],
  [
   14,
   0,
   2,
   2
  ],
  [
   15,
   0,
   2,
   3
  ],
  [
   16,
   0,
   2,
   4
  ]
 ],
 "notes": [
  {
   "id": 1,
   "rect": [
    -420,
    -200,
    600,
    90
   ],
   "text": "Standard Lit: what imported models use. Base Map x Base Color x vertex color x the Model's tint; Normal Map (tangent space); Metallic, Smoothness, Emission. Edit it, or make your own graph and pick it in a material."
  }
 ],
 "view": [
  0,
  0,
  1.0
 ]
}
)json";
}
}  // namespace

bool ensureStandardLit(AssetDatabase& assets, std::string* error, bool* created) {
    if (assets.find(kStandardLitId)) return true;
    const fs::path path = assets.assetsDir() / "Shaders" / "Standard Lit.shadergraph";
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    if (!fs::exists(path, ec)) {
        std::ofstream out(path, std::ios::binary);
        out << standardLitGraph();
        if (!out) {
            if (error) *error = "cannot write " + pathToUtf8(path);
            return false;
        }
    }
    fs::path meta = path;
    meta += ".meta";
    scene::writeJson(meta, nlohmann::json{{"guid", AssetDatabase::idToString(kStandardLitId)}, {"type", "shader graph"}});
    assets.ensure(path);
    if (created) *created = true;
    return true;
}

}  // namespace me::editor
