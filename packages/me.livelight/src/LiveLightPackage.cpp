// Runtime object of package me.livelight: the renderer extension that finds light with rays (render/LiveLight.cpp).
#include "../render/LiveLightRendering.h"
#include "me/packages/Package.h"

namespace me {
namespace {

class LiveLightPackage final : public Package {
public:
    LiveLightPackage() { render::registerLiveLight(); }
    ~LiveLightPackage() override { render::unregisterLiveLight(); }
};

}  // namespace

std::unique_ptr<Package> createLiveLightPackage() { return std::make_unique<LiveLightPackage>(); }

}  // namespace me
