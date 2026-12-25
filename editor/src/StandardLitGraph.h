#pragma once
// The text of the Standard Lit graph (StandardLit.cpp writes it into projects; render_tests draws with it).

namespace me::editor {

inline const char* standardLitGraph() {
    return R"json({
"version": 1,
"settings": {"model": "lit", "transparent": false, "blend": "alpha", "cull": "back", "depthWrite": "auto", "depthTest": "lessEqual", "alphaClip": false, "normalSpace": "tangent", "queue": 0},
"properties": [
  {"id": "5a0000a1", "name": "Base Map", "reference": "_BaseMap", "type": "texture2d", "value": [0, 0, 0, 0], "hdr": false, "slider": false, "min": 0.0, "max": 1.0, "exposed": true, "texture": "0000000000000000", "default": "white", "filter": "trilinear", "wrap": "repeat"},
  {"id": "5a0000a2", "name": "Base Color", "reference": "_BaseColor", "type": "color", "value": [1, 1, 1, 1], "hdr": false, "slider": false, "min": 0.0, "max": 1.0, "exposed": true},
  {"id": "5a0000a3", "name": "Normal Map", "reference": "_NormalMap", "type": "texture2d", "value": [0, 0, 0, 0], "hdr": false, "slider": false, "min": 0.0, "max": 1.0, "exposed": true, "texture": "0000000000000000", "default": "normal", "filter": "trilinear", "wrap": "repeat"},
  {"id": "5a0000a7", "name": "Normal Strength", "reference": "_NormalStrength", "type": "float", "value": [1, 0, 0, 0], "hdr": false, "slider": true, "min": 0.0, "max": 2.0, "exposed": true},
  {"id": "5a0000a8", "name": "ORM Map", "reference": "_OrmMap", "type": "texture2d", "value": [0, 0, 0, 0], "hdr": false, "slider": false, "min": 0.0, "max": 1.0, "exposed": true, "texture": "0000000000000000", "default": "white", "filter": "trilinear", "wrap": "repeat"},
  {"id": "5a0000a4", "name": "Metallic", "reference": "_Metallic", "type": "float", "value": [0, 0, 0, 0], "hdr": false, "slider": true, "min": 0.0, "max": 1.0, "exposed": true},
  {"id": "5a0000a5", "name": "Smoothness", "reference": "_Smoothness", "type": "float", "value": [0.3, 0, 0, 0], "hdr": false, "slider": true, "min": 0.0, "max": 1.0, "exposed": true},
  {"id": "5a0000a9", "name": "Occlusion Strength", "reference": "_OcclusionStrength", "type": "float", "value": [1, 0, 0, 0], "hdr": false, "slider": true, "min": 0.0, "max": 1.0, "exposed": true},
  {"id": "5a0000aa", "name": "Emission Map", "reference": "_EmissionMap", "type": "texture2d", "value": [0, 0, 0, 0], "hdr": false, "slider": false, "min": 0.0, "max": 1.0, "exposed": true, "texture": "0000000000000000", "default": "white", "filter": "trilinear", "wrap": "repeat"},
  {"id": "5a0000a6", "name": "Emission", "reference": "_EmissionColor", "type": "color", "value": [0, 0, 0, 1], "hdr": true, "slider": false, "min": 0.0, "max": 1.0, "exposed": true}
],
"nodes": [
  {"id": 1, "type": "master.vertex", "pos": [700, -200]},
  {"id": 2, "type": "master.fragment", "pos": [700, 0]},
  {"id": 3, "type": "property", "pos": [-400, -60], "options": {"Property": "5a0000a1"}},
  {"id": 4, "type": "texture.sample", "pos": [-200, -60], "options": {"Type": 0, "Default": 0, "Filter": 2, "Wrap": 0}},
  {"id": 5, "type": "property", "pos": [-200, 120], "options": {"Property": "5a0000a2"}},
  {"id": 6, "type": "math.multiply", "pos": [40, 0]},
  {"id": 7, "type": "input.vertexcolor", "pos": [40, 140]},
  {"id": 8, "type": "math.multiply", "pos": [220, 40]},
  {"id": 9, "type": "input.object", "pos": [220, 180]},
  {"id": 10, "type": "math.multiply", "pos": [400, 60]},
  {"id": 11, "type": "channel.split", "pos": [540, 160]},
  {"id": 12, "type": "property", "pos": [-400, 260], "options": {"Property": "5a0000a3"}},
  {"id": 13, "type": "texture.sample", "pos": [-200, 260], "options": {"Type": 1, "Default": 3, "Filter": 2, "Wrap": 0}},
  {"id": 14, "type": "property", "pos": [-200, 760], "options": {"Property": "5a0000a4"}},
  {"id": 15, "type": "property", "pos": [-400, 860], "options": {"Property": "5a0000a5"}},
  {"id": 16, "type": "property", "pos": [0, 1140], "options": {"Property": "5a0000a6"}},
  {"id": 17, "type": "art.normalstrength", "pos": [220, 300]},
  {"id": 18, "type": "property", "pos": [0, 400], "options": {"Property": "5a0000a7"}},
  {"id": 19, "type": "property", "pos": [-400, 540], "options": {"Property": "5a0000a8"}},
  {"id": 20, "type": "texture.sample", "pos": [-200, 540], "options": {"Type": 0, "Default": 0, "Filter": 2, "Wrap": 0}},
  {"id": 21, "type": "math.multiply", "pos": [220, 480]},
  {"id": 22, "type": "math.oneminus", "pos": [-200, 860]},
  {"id": 23, "type": "math.multiply", "pos": [40, 700]},
  {"id": 24, "type": "math.oneminus", "pos": [220, 700]},
  {"id": 25, "type": "property", "pos": [0, 860], "options": {"Property": "5a0000a9"}},
  {"id": 26, "type": "math.lerp", "pos": [220, 840], "values": {"0": [1, 1, 1, 1]}},
  {"id": 27, "type": "property", "pos": [-400, 1000], "options": {"Property": "5a0000aa"}},
  {"id": 28, "type": "texture.sample", "pos": [-200, 1000], "options": {"Type": 0, "Default": 0, "Filter": 2, "Wrap": 0}},
  {"id": 29, "type": "math.multiply", "pos": [220, 1020]}
],
"links": [
  [3, 0, 4, 0], [4, 0, 6, 0], [5, 0, 6, 1], [6, 0, 8, 0], [7, 0, 8, 1], [8, 0, 10, 0], [9, 3, 10, 1], [10, 0, 2, 0],
  [10, 0, 11, 0], [11, 3, 2, 6], [12, 0, 13, 0], [13, 5, 17, 0], [18, 0, 17, 1], [17, 0, 2, 1], [19, 0, 20, 0], [20, 3, 21, 0],
  [14, 0, 21, 1], [21, 0, 2, 2], [15, 0, 22, 0], [20, 2, 23, 0], [22, 0, 23, 1], [23, 0, 24, 0], [24, 0, 2, 3], [20, 1, 26, 1],
  [25, 0, 26, 2], [26, 0, 2, 5], [27, 0, 28, 0], [28, 0, 29, 0], [16, 0, 29, 1], [29, 0, 2, 4]
],
"notes": [{"id": 1, "rect": [-420, -260, 700, 150], "text": "Standard Lit: what imported models use. Base Map x Base Color x vertex color x the Model's tint; Normal Map (tangent space, green up). ORM Map: occlusion in red, roughness in green, metallic in blue, as in glTF; Metallic multiplies it, Smoothness 0 leaves its roughness as it is and 1 makes it a mirror. Emission Map x Emission. A map that is not set is white. Edit the graph, or make your own and pick it in a material."}],
"view": [0, 0, 1.0]
}
)json";
}

// What earlier engines wrote: a project's file that still is one of these was never edited and gets the current graph.
inline constexpr const char* kEarlierGraphs[] = {
    // up to 0.8: no ORM and emission maps
    R"json({
"version": 1,
"settings": {"model": "lit", "transparent": false, "blend": "alpha", "cull": "back", "depthWrite": "auto", "depthTest": "lessEqual", "alphaClip": false, "normalSpace": "tangent", "queue": 0},
"properties": [
  {"id": "5a0000a1", "name": "Base Map", "reference": "_BaseMap", "type": "texture2d", "value": [0, 0, 0, 0], "hdr": false, "slider": false, "min": 0.0, "max": 1.0, "exposed": true, "texture": "0000000000000000", "default": "white", "filter": "trilinear", "wrap": "repeat"},
  {"id": "5a0000a2", "name": "Base Color", "reference": "_BaseColor", "type": "color", "value": [1, 1, 1, 1], "hdr": false, "slider": false, "min": 0.0, "max": 1.0, "exposed": true},
  {"id": "5a0000a3", "name": "Normal Map", "reference": "_NormalMap", "type": "texture2d", "value": [0, 0, 0, 0], "hdr": false, "slider": false, "min": 0.0, "max": 1.0, "exposed": true, "texture": "0000000000000000", "default": "normal", "filter": "trilinear", "wrap": "repeat"},
  {"id": "5a0000a4", "name": "Metallic", "reference": "_Metallic", "type": "float", "value": [0, 0, 0, 0], "hdr": false, "slider": true, "min": 0.0, "max": 1.0, "exposed": true},
  {"id": "5a0000a5", "name": "Smoothness", "reference": "_Smoothness", "type": "float", "value": [0.3, 0, 0, 0], "hdr": false, "slider": true, "min": 0.0, "max": 1.0, "exposed": true},
  {"id": "5a0000a6", "name": "Emission", "reference": "_EmissionColor", "type": "color", "value": [0, 0, 0, 1], "hdr": true, "slider": false, "min": 0.0, "max": 1.0, "exposed": true}
],
"nodes": [
  {"id": 1, "type": "master.vertex", "pos": [700, -200]},
  {"id": 2, "type": "master.fragment", "pos": [700, 0]},
  {"id": 3, "type": "property", "pos": [-400, -60], "options": {"Property": "5a0000a1"}},
  {"id": 4, "type": "texture.sample", "pos": [-200, -60], "options": {"Type": 0, "Default": 0, "Filter": 2, "Wrap": 0}},
  {"id": 5, "type": "property", "pos": [-200, 120], "options": {"Property": "5a0000a2"}},
  {"id": 6, "type": "math.multiply", "pos": [40, 0]},
  {"id": 7, "type": "input.vertexcolor", "pos": [40, 140]},
  {"id": 8, "type": "math.multiply", "pos": [220, 40]},
  {"id": 9, "type": "input.object", "pos": [220, 180]},
  {"id": 10, "type": "math.multiply", "pos": [400, 60]},
  {"id": 11, "type": "channel.split", "pos": [540, 160]},
  {"id": 12, "type": "property", "pos": [-400, 260], "options": {"Property": "5a0000a3"}},
  {"id": 13, "type": "texture.sample", "pos": [-200, 260], "options": {"Type": 1, "Default": 3, "Filter": 2, "Wrap": 0}},
  {"id": 14, "type": "property", "pos": [400, 320], "options": {"Property": "5a0000a4"}},
  {"id": 15, "type": "property", "pos": [400, 380], "options": {"Property": "5a0000a5"}},
  {"id": 16, "type": "property", "pos": [400, 440], "options": {"Property": "5a0000a6"}}
],
"links": [
  [3, 0, 4, 0], [4, 0, 6, 0], [5, 0, 6, 1], [6, 0, 8, 0], [7, 0, 8, 1], [8, 0, 10, 0], [9, 3, 10, 1], [10, 0, 2, 0],
  [10, 0, 11, 0], [11, 3, 2, 6], [12, 0, 13, 0], [13, 5, 2, 1], [14, 0, 2, 2], [15, 0, 2, 3], [16, 0, 2, 4]
],
"view": [0, 0, 1.0]
}
)json",
};

}  // namespace me::editor
