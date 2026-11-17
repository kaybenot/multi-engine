#pragma once
// The Vulkan WindowBackend (VulkanWindow.cpp), private to me.graphics.
#include <memory>

#include "me/render/WindowBackend.h"

namespace me::render {

class VulkanContext;

std::unique_ptr<WindowBackend> createVulkanWindow();
// The VulkanContext of a Vulkan backend (nullptr for another API).
VulkanContext* vulkanContextOf(WindowBackend* backend);

}  // namespace me::render
