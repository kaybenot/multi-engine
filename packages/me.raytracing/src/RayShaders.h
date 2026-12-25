#pragma once
// Reading the package's compiled shaders (RayTracer.cpp).
#include <cstdint>
#include <string>
#include <vector>

namespace me::raytracing {

/// SPIR-V words, or WGSL text padded to whole words; empty (and `error`) when the file is missing.
std::vector<uint32_t> readRayShader(const std::string& path, std::string* error);

}  // namespace me::raytracing
