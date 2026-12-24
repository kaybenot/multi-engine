// The pictures of an impostor, for the shader that makes them (impostorpack.slang) and the one that shows them
// (impostor.slang): which way each of them looks, and how it keeps the normals.
static const uint kViews = 8;  // in a row, and rows (ImpostorRenderer.cpp too)

// The camera of a picture taken from direction d: right and up (ImpostorRenderer.cpp: pictureView).
void basis(float3 d, out float3 right, out float3 up)
{
    float2 r = float2(d.z, -d.x);
    float l = length(r);
    right = l > 1e-3 ? float3(r.x / l, 0.0, r.y / l) : float3(1.0, 0.0, 0.0);
    up = cross(d, right);
}

// Where on that square a picture of the grid is taken from, `grid` 0..1.
float3 directionOf(float2 grid)
{
    float2 g = grid * 2.0 - 1.0;
    float2 p = float2(g.x + g.y, g.x - g.y) * 0.5;
    return normalize(float3(p.x, 1.0 - abs(p.x) - abs(p.y), p.y));
}

// A normal as the picture keeps it: seen from its camera, right and up. All that a camera sees faces it, so the third part
// follows, and unlike in an octahedral normal nothing jumps between two pixels: they can be mixed.
float2 packPictureNormal(float3 n, float2 tile)
{
    float3 d = directionOf(tile / float(kViews - 1)), right, up;
    basis(d, right, up);
    float2 p = float2(dot(n, right), dot(n, up));
    return p / max(length(p), 1.0) * 0.5 + 0.5;
}
float3 pictureNormal(float2 packed, float2 tile)
{
    float3 d = directionOf(tile / float(kViews - 1)), right, up;
    basis(d, right, up);
    float2 p = packed * 2.0 - 1.0;
    return right * p.x + up * p.y + d * sqrt(saturate(1.0 - dot(p, p)));
}
