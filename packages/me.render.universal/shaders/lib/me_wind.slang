// The wind (environment effect Wind): how hard it blows at a place, and how plants give in to it. The same function
// moves grass, trees (SceneInstance::wind) and whatever a shader graph or a package asks it for, so a gust that
// crosses a meadow goes on through the forest behind it.
#pragma once
#include "me_core.slang"

float2 meWindDirection() { return meFrame.wind.xy; }  // xz, unit length: where it blows to
float meWindSpeed() { return meFrame.wind.z; }        // m/s, on average

// How hard it blows at a place in the world, as a share of the average: 1 - gusts .. 1 + gusts. Gusts travel with the wind.
float meWindGust(float2 worldXZ)
{
    float along = dot(worldXZ, meFrame.wind.xy) * meFrame.wind2.x - meFrame.wind2.y;
    float across = dot(worldXZ, float2(-meFrame.wind.y, meFrame.wind.x)) * meFrame.wind2.x;
    // (whole multiples of `along`: its phase starts again from 0 now and then)
    float g = 0.45 * sin(along + 1.6 * sin(across * 0.6)) + 0.35 * sin(2.0 * along + 1.9 * across) + 0.2 * sin(3.0 * along - 2.7 * across + 1.3);
    return 1.0 + meFrame.wind.w * g;
}

// How far the wind moves a point of a plant that stands at `foot`: the whole plant leans and swings back, its twigs and
// leaves tremble. Nothing moves at the ground, and the plant keeps about its length. `amount`: 1 = like a tree.
float3 meWindSway(float3 foot, float3 position, float amount)
{
    float height = position.y - foot.y;
    if (height <= 0.0 || meFrame.wind.z <= 0.0)
        return float3(0, 0, 0);
    float2 at = meAbsoluteWorld(foot).xz;
    float force = meFrame.wind.z * meWindGust(at) * amount;
    float phase = dot(at, float2(0.73, 1.31));
    float t = meFrame.time.x;
    // tall plants swing slowly
    float swing = 0.75 + 0.25 * sin(t * 4.0 / sqrt(height + 1.0) * 1.7 + phase);
    float lean = min(0.0013 * force * height * sqrt(height) * swing, 0.5 * height);
    float out_ = saturate(length(position.xz - foot.xz));  // (the trunk does not tremble)
    float3 p = meAbsoluteWorld(position);
    float tremble = 0.0035 * force * out_;
    float3 leaves = float3(sin(t * 7.1 + p.x * 2.3 + p.y), 0.7 * sin(t * 8.3 + p.z * 2.9 + p.x), sin(t * 6.7 + p.z * 2.1 + p.y * 1.3)) * tremble;
    float down = lean * lean / (2.0 * max(height, 0.1));
    return float3(meFrame.wind.x * lean, -down, meFrame.wind.y * lean) + leaves;
}
