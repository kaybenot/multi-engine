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
#include "me/rhi/CommandList.h"
#include "me/rhi/Rhi.h"

namespace me::editor {

void EditorApp::updateScreenshots() {
    if (screenshots_.empty()) return;
    // a hidden or minimized window draws offscreen while a screenshot waits (AgentMode.cpp: framesWanted)
    if (app_ && !app_->offscreen() && (SDL_GetWindowFlags(window_) & (SDL_WINDOW_MINIMIZED | SDL_WINDOW_HIDDEN))) return;
    for (auto it = screenshots_.begin(); it != screenshots_.end();) {
        if (it->reply.finished()) {  // timed out
            if (it->restoreCamera) sceneView_.camera() = it->savedCamera;
            it = screenshots_.erase(it);
            continue;
        }
        if (--it->frames > 0) {
            ++it;
            continue;
        }
        // the view is a tab behind another one: bring it to the front and give it a few frames
        if (!it->broughtToFront && (it->game ? !game_.visible() : !sceneView_.visible())) {
            it->broughtToFront = true;
            focusTabRequest_ = it->game ? "Game" : "Viewport";
            it->frames = 4;
            ++it;
            continue;
        }
        if (it->sharpFrames > 0 && (scene_->loadingAssets() > 0 || !scene_->texturesSharp())) {
            --it->sharpFrames;
            ++it;
            continue;
        }
        uint32_t width = 0, height = 0;
        std::string error;
        if (it->game && !game_.visible()) error = "the Game view is not on screen (another tab is in front of it)";
        else if (!it->game && !sceneView_.visible()) error = "the Scene view is not on screen (another tab is in front of it)";
        std::string png = error.empty() ? captureView(it->game ? game_.target() : 0, it->maxWidth, width, height, &error) : std::string();
        if (it->restoreCamera) sceneView_.camera() = it->savedCamera;
        if (png.empty()) {
            it->reply.finish(ToolResult::error("The screenshot failed: " + error));
        } else {
            std::string caption = std::to_string(width) + "x" + std::to_string(height) + (it->game ? " PNG of the Game view" : " PNG of the Scene view");
            if (it->game && play_.running()) caption += " (play mode, client" + std::to_string(game_.clientIndex()) + "'s camera)";
            else if (it->game) caption += " (edit mode: the scene's camera)";
            else if (play_.running()) caption += " (play mode, " + play_.viewedKey() + " world)";
            it->reply.finish(ToolResult::image(std::move(png), "image/png", caption));
        }
        it = screenshots_.erase(it);
    }
}

std::string EditorApp::captureView(render::SceneRenderer::TargetHandle target, uint32_t maxWidth, uint32_t& outWidth, uint32_t& outHeight,
                                   std::string* error) {
    scene_->setTarget(target);
    const uint32_t width = scene_->width(), height = scene_->height();
    const rhi::Texture image = scene_->colorImage();
    scene_->setTarget(0);
    if (!image || width == 0 || height == 0) {
        if (error) *error = "the scene view has not been rendered yet";
        return {};
    }
    // GPU -> CPU copy (the image is SHADER_READ_ONLY after the scene was rendered)
    const uint64_t bytes = uint64_t{width} * height * 4;
    const rhi::Buffer buffer = ctx_->createBuffer({bytes, rhi::buffer_usage::TransferDst, rhi::Memory::Readback, "Screenshot readback"});
    if (!buffer) {
        if (error) *error = "out of memory";
        return {};
    }
    ctx_->immediate([&](rhi::CommandList& cmd) {
        rhi::imageBarrier(cmd, image, rhi::aspect::Color, rhi::Layout::ShaderReadOnly,
                                            rhi::Layout::TransferSrc, rhi::stage::AllCommands,
                                            rhi::access::ColorAttachmentWrite | rhi::access::ShaderWrite, rhi::stage::Copy,
                                            rhi::access::TransferRead);
        rhi::BufferTextureCopy copy{};
        copy.texture.aspect = rhi::aspect::Color;
        copy.texture.mip = 0;
        copy.texture.baseLayer = 0;
        copy.texture.layerCount = 1;
        copy.texture.width = width;
        copy.texture.height = height;
        copy.texture.depth = 1;
        cmd.copyTextureToBuffer(image, rhi::Layout::TransferSrc, buffer, std::span<const rhi::BufferTextureCopy>(&copy, 1));
        rhi::imageBarrier(cmd, image, rhi::aspect::Color, rhi::Layout::TransferSrc,
                                            rhi::Layout::ShaderReadOnly, rhi::stage::Copy, 0,
                                            rhi::stage::FragmentShader, rhi::access::ShaderSampledRead);
    });
    ctx_->invalidate(buffer, 0, bytes);
    const auto* mapped = static_cast<const uint8_t*>(ctx_->mapped(buffer));
    std::vector<uint8_t> rgba(mapped, mapped + bytes);
    ctx_->destroyBuffer(buffer);
    for (size_t i = 3; i < rgba.size(); i += 4) rgba[i] = 255;  // opaque picture
    return encodePng(rgba, width, height, maxWidth, outWidth, outHeight, error);
}

std::string EditorApp::encodePng(const std::vector<uint8_t>& rgba, uint32_t width, uint32_t height, uint32_t maxWidth, uint32_t& outWidth,
                                 uint32_t& outHeight, std::string* error) {
    // RGBA8 -> SDL surface -> scaled -> PNG in memory
    SDL_Surface* surface = SDL_CreateSurfaceFrom(static_cast<int>(width), static_cast<int>(height), SDL_PIXELFORMAT_RGBA32,
                                                 const_cast<uint8_t*>(rgba.data()), static_cast<int>(width * 4));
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
