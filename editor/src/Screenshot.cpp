// Screenshots of the Scene view or the Game view for the view_screenshot tool: the renderer's
// color target of that view is copied to the CPU after it was rendered, scaled down and encoded
// as PNG (SDL).
//
// A request waits two frames: the camera of the request is used by the next frame's render, and
// the copy is made once that frame was submitted (the copy is submitted after it on the same
// queue, so the GPU finishes the frame first).
#include <cstring>

#include <SDL3/SDL_iostream.h>
#include <SDL3/SDL_surface.h>
#include <SDL3/SDL_video.h>

#include "EditorApp.h"
#include "me/core/Log.h"
#include "me/render/SceneRenderer.h"
#include "me/render/VulkanContext.h"

namespace me::editor {

void EditorApp::updateScreenshots() {
    if (screenshots_.empty()) return;
    if (window_ && (SDL_GetWindowFlags(window_) & SDL_WINDOW_MINIMIZED)) return;  // nothing is rendered: the timeout answers
    for (auto it = screenshots_.begin(); it != screenshots_.end();) {
        if (it->reply.finished()) {  // timed out
            if (it->restoreCamera) camera_ = it->savedCamera;
            it = screenshots_.erase(it);
            continue;
        }
        if (--it->frames > 0) {
            ++it;
            continue;
        }
        uint32_t width = 0, height = 0;
        std::string error;
        if (it->game && !gameVisible_) error = "the Game view is not on screen (another tab is in front of it)";
        else if (!it->game && !sceneVisible_) error = "the Scene view is not on screen (another tab is in front of it)";
        std::string png = error.empty() ? captureView(it->game ? gameTarget_ : 0, it->maxWidth, width, height, &error) : std::string();
        if (it->restoreCamera) camera_ = it->savedCamera;
        if (png.empty()) {
            it->reply.finish(ToolResult::error("The screenshot failed: " + error));
        } else {
            std::string caption = std::to_string(width) + "x" + std::to_string(height) + (it->game ? " PNG of the Game view" : " PNG of the Scene view");
            if (it->game && session_) caption += " (play mode, client" + std::to_string(gameClient_) + "'s camera)";
            else if (it->game) caption += " (edit mode: the scene's camera)";
            else if (session_) caption += " (play mode, " + (viewedPlayWorld_ == 0 ? std::string("server") : "client" + std::to_string(viewedPlayWorld_ - 1)) + " world)";
            it->reply.finish(ToolResult::image(std::move(png), "image/png", caption));
        }
        it = screenshots_.erase(it);
    }
}

std::string EditorApp::captureView(render::SceneRenderer::TargetHandle target, uint32_t maxWidth, uint32_t& outWidth, uint32_t& outHeight,
                                   std::string* error) {
    scene_->setTarget(target);
    const uint32_t width = scene_->width(), height = scene_->height();
    const VkImage image = scene_->colorImage();
    scene_->setTarget(0);
    if (!image || width == 0 || height == 0) {
        if (error) *error = "the scene view has not been rendered yet";
        return {};
    }
    // GPU -> CPU copy (the image is SHADER_READ_ONLY after the scene was rendered)
    const VkDeviceSize bytes = VkDeviceSize{width} * height * 4;
    VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bci.size = bytes;
    bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VmaAllocationCreateInfo aci{};
    aci.usage = VMA_MEMORY_USAGE_AUTO;
    aci.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    VkBuffer buffer = VK_NULL_HANDLE;
    VmaAllocation allocation = VK_NULL_HANDLE;
    VmaAllocationInfo info{};
    if (vmaCreateBuffer(ctx_->allocator(), &bci, &aci, &buffer, &allocation, &info) != VK_SUCCESS) {
        if (error) *error = "out of memory";
        return {};
    }
    ctx_->immediate([&](VkCommandBuffer cmd) {
        render::VulkanContext::imageBarrier(cmd, image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                                            VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_2_COPY_BIT,
                                            VK_ACCESS_2_TRANSFER_READ_BIT);
        VkBufferImageCopy copy{};
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.imageExtent = {width, height, 1};
        vkCmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer, 1, &copy);
        render::VulkanContext::imageBarrier(cmd, image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_COPY_BIT, 0,
                                            VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    });
    vmaInvalidateAllocation(ctx_->allocator(), allocation, 0, bytes);
    std::vector<uint8_t> rgba(static_cast<const uint8_t*>(info.pMappedData), static_cast<const uint8_t*>(info.pMappedData) + bytes);
    vmaDestroyBuffer(ctx_->allocator(), buffer, allocation);
    for (size_t i = 3; i < rgba.size(); i += 4) rgba[i] = 255;  // opaque picture

    // RGBA8 -> SDL surface -> scaled -> PNG in memory
    SDL_Surface* surface = SDL_CreateSurfaceFrom(static_cast<int>(width), static_cast<int>(height), SDL_PIXELFORMAT_RGBA32, rgba.data(),
                                                 static_cast<int>(width * 4));
    if (!surface) {
        if (error) *error = SDL_GetError();
        return {};
    }
    SDL_Surface* scaled = surface;
    outWidth = width;
    outHeight = height;
    if (width > maxWidth) {
        outWidth = maxWidth;
        outHeight = std::max<uint32_t>(1, static_cast<uint32_t>(static_cast<uint64_t>(height) * maxWidth / width));
        scaled = SDL_ScaleSurface(surface, static_cast<int>(outWidth), static_cast<int>(outHeight), SDL_SCALEMODE_LINEAR);
        if (!scaled) {
            if (error) *error = SDL_GetError();
            SDL_DestroySurface(surface);
            return {};
        }
    }
    std::string png;
    SDL_IOStream* io = SDL_IOFromDynamicMem();
    if (io && SDL_SavePNG_IO(scaled, io, false)) {
        const Sint64 size = SDL_TellIO(io);
        const void* data = SDL_GetPointerProperty(SDL_GetIOProperties(io), SDL_PROP_IOSTREAM_DYNAMIC_MEMORY_POINTER, nullptr);
        if (data && size > 0) png.assign(static_cast<const char*>(data), static_cast<size_t>(size));
    } else if (error) {
        *error = SDL_GetError();
    }
    if (io) SDL_CloseIO(io);
    if (scaled != surface) SDL_DestroySurface(scaled);
    SDL_DestroySurface(surface);
    if (png.empty() && error && error->empty()) *error = "PNG encoding failed";
    return png;
}

}  // namespace me::editor
