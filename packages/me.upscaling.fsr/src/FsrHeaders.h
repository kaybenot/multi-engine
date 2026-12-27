#pragma once
// AMD's headers as they come: written for Windows, and with warnings of their own. Those for Vulkan and those for
// Direct3D 12 give one name to different things, so a file has the ones or the others (ME_FSR_DIRECT3D before this header).
#include <volk.h>

#if !defined(_WIN32) && !defined(__declspec)
#define __declspec(x)
#endif
#ifdef _MSC_VER
#pragma warning(push, 0)
#else
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wall"
#pragma GCC diagnostic ignored "-Wextra"
#pragma GCC diagnostic ignored "-Wpedantic"
#pragma GCC diagnostic ignored "-Wattributes"
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#endif
#include <api/include/ffx_api.h>
#include <api/include/ffx_api_types.h>
#include <framegeneration/include/ffx_framegeneration.h>
#include <upscalers/include/ffx_upscale.h>
#ifdef ME_FSR_DIRECT3D
#include <api/include/dx12/ffx_api_dx12.h>
#include <framegeneration/include/dx12/ffx_api_framegeneration_dx12.h>
#else
#include <api/include/vk/ffx_api_vk.h>
#include <framegeneration/include/vk/ffx_api_framegeneration_vk.h>
#endif
#ifdef _MSC_VER
#pragma warning(pop)
#else
#pragma GCC diagnostic pop
#endif
