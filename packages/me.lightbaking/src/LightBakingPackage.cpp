// Runtime object of package me.lightbaking. It holds nothing: who bakes calls collectBakeScene (BakeScene.h).
#include "me/packages/Package.h"

namespace me {
namespace {
class LightBakingPackage final : public Package {};
}  // namespace

std::unique_ptr<Package> createLightBakingPackage() { return std::make_unique<LightBakingPackage>(); }

}  // namespace me
