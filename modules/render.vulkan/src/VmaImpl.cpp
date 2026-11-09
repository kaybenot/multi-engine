// The single translation unit that contains the Vulkan Memory Allocator implementation.
// Functions come from volk at run time (no static linking against vulkan-1).
#define VMA_IMPLEMENTATION
#define VMA_STATIC_VULKAN_FUNCTIONS 0
#define VMA_DYNAMIC_VULKAN_FUNCTIONS 1
#include <volk.h>
#include <vk_mem_alloc.h>
