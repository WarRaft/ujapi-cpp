// Direct3D 8 drawn by Vulkan (ujapi.ini's renderer=vulkan): frame.cpp's
// draws (what the game's state says) recorded and drawn at Present, as
// Direct3D 11's gpu.cpp draws them, with the same shaders (hlsl.cpp's
// generic one, SPIR-V made by tools/spirv.sh: spirv.h).
//
// - The loader (vulkan-1.dll) and its functions taken at run time; Vulkan
//   1.1 (the viewport's height negative: Direct3D's picture, y down).
// - Frames in flight (2): each its command buffer, fence, rings (vertices,
//   indices, pixels on their way; constants) and descriptor pools; what a
//   frame used kept until its fence says the GPU is done.
// - Textures and static buffers: the GPU's own memory, copied from the ring
//   by commands recorded as the draws come (before the batch's passes);
//   one written again in its batch is given a new copy (as gpu.cpp).
// - Memory: blocks of 64 MB, parts of them given out (Vulkan's allocations
//   are few).
// - Pipelines: one a vertex format, primitive and states (made the first
//   time a draw needs them); the vertex format's missing inputs read from a
//   buffer of zeros.
// - Passes: the camera's depth, the ambient occlusion, the sun's shadow
//   map, the picture (into a back buffer of the game's size), the picture
//   copied for the water; the back buffer stretched onto the swap chain's
//   image.
#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_WIN32_KHR
#include "../d3d11/frame.h"
#include "../hook/patch.h"
#include "spirv.h"

#include <vulkan/vulkan.h>

#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <initializer_list>
#include <map>
#include <tuple>

namespace ujapi {
namespace d11 {
namespace {

// The functions: the loader's, the instance's, the device's.
#define VK_GLOBAL(X) X(vkCreateInstance) X(vkEnumerateInstanceExtensionProperties) X(vkEnumerateInstanceLayerProperties)
#define VK_INSTANCE(X)                                                                                                                              \
    X(vkDestroyInstance)                                                                                                                            \
    X(vkEnumeratePhysicalDevices)                                                                                                                   \
    X(vkGetPhysicalDeviceProperties)                                                                                                                \
    X(vkGetPhysicalDeviceFeatures)                                                                                                                  \
    X(vkGetPhysicalDeviceQueueFamilyProperties)                                                                                                     \
    X(vkGetPhysicalDeviceMemoryProperties)                                                                                                          \
    X(vkGetPhysicalDeviceFormatProperties)                                                                                                          \
    X(vkEnumerateDeviceExtensionProperties)                                                                                                         \
    X(vkCreateDevice)                                                                                                                               \
    X(vkGetDeviceProcAddr)                                                                                                                          \
    X(vkCreateWin32SurfaceKHR)                                                                                                                      \
    X(vkDestroySurfaceKHR)                                                                                                                          \
    X(vkGetPhysicalDeviceSurfaceSupportKHR)                                                                                                         \
    X(vkGetPhysicalDeviceSurfaceCapabilitiesKHR)                                                                                                    \
    X(vkGetPhysicalDeviceSurfaceFormatsKHR)                                                                                                         \
    X(vkGetPhysicalDeviceSurfacePresentModesKHR)
#define VK_DEBUG(X) X(vkCreateDebugUtilsMessengerEXT) X(vkDestroyDebugUtilsMessengerEXT)
#define VK_DEVICE(X)                                                                                                                                \
    X(vkDestroyDevice)                                                                                                                              \
    X(vkGetDeviceQueue)                                                                                                                             \
    X(vkDeviceWaitIdle)                                                                                                                             \
    X(vkCreateCommandPool)                                                                                                                          \
    X(vkDestroyCommandPool)                                                                                                                         \
    X(vkAllocateCommandBuffers)                                                                                                                     \
    X(vkBeginCommandBuffer)                                                                                                                         \
    X(vkEndCommandBuffer)                                                                                                                           \
    X(vkResetCommandBuffer)                                                                                                                         \
    X(vkQueueSubmit)                                                                                                                                \
    X(vkQueuePresentKHR)                                                                                                                            \
    X(vkCreateFence)                                                                                                                                \
    X(vkDestroyFence)                                                                                                                               \
    X(vkWaitForFences)                                                                                                                              \
    X(vkResetFences)                                                                                                                                \
    X(vkCreateSemaphore)                                                                                                                            \
    X(vkDestroySemaphore)                                                                                                                           \
    X(vkAllocateMemory)                                                                                                                             \
    X(vkFreeMemory)                                                                                                                                 \
    X(vkMapMemory)                                                                                                                                  \
    X(vkCreateBuffer)                                                                                                                               \
    X(vkDestroyBuffer)                                                                                                                              \
    X(vkGetBufferMemoryRequirements)                                                                                                                \
    X(vkBindBufferMemory)                                                                                                                           \
    X(vkCreateImage)                                                                                                                                \
    X(vkDestroyImage)                                                                                                                               \
    X(vkGetImageMemoryRequirements)                                                                                                                 \
    X(vkBindImageMemory)                                                                                                                            \
    X(vkCreateImageView)                                                                                                                            \
    X(vkDestroyImageView)                                                                                                                           \
    X(vkCreateSampler)                                                                                                                              \
    X(vkDestroySampler)                                                                                                                             \
    X(vkCreateShaderModule)                                                                                                                         \
    X(vkDestroyShaderModule)                                                                                                                        \
    X(vkCreateRenderPass)                                                                                                                           \
    X(vkDestroyRenderPass)                                                                                                                          \
    X(vkCreateFramebuffer)                                                                                                                          \
    X(vkDestroyFramebuffer)                                                                                                                         \
    X(vkCreateDescriptorSetLayout)                                                                                                                  \
    X(vkDestroyDescriptorSetLayout)                                                                                                                 \
    X(vkCreatePipelineLayout)                                                                                                                       \
    X(vkDestroyPipelineLayout)                                                                                                                      \
    X(vkCreateGraphicsPipelines)                                                                                                                    \
    X(vkDestroyPipeline)                                                                                                                            \
    X(vkCreatePipelineCache)                                                                                                                        \
    X(vkDestroyPipelineCache)                                                                                                                       \
    X(vkCreateDescriptorPool)                                                                                                                       \
    X(vkDestroyDescriptorPool)                                                                                                                      \
    X(vkResetDescriptorPool)                                                                                                                        \
    X(vkAllocateDescriptorSets)                                                                                                                     \
    X(vkUpdateDescriptorSets)                                                                                                                       \
    X(vkCreateSwapchainKHR)                                                                                                                         \
    X(vkDestroySwapchainKHR)                                                                                                                        \
    X(vkGetSwapchainImagesKHR)                                                                                                                      \
    X(vkAcquireNextImageKHR)                                                                                                                        \
    X(vkCmdPipelineBarrier)                                                                                                                         \
    X(vkCmdCopyBufferToImage)                                                                                                                       \
    X(vkCmdCopyBuffer)                                                                                                                              \
    X(vkCmdCopyImage)                                                                                                                               \
    X(vkCmdBlitImage)                                                                                                                               \
    X(vkCmdClearColorImage)                                                                                                                         \
    X(vkCmdClearDepthStencilImage)                                                                                                                  \
    X(vkCmdBeginRenderPass)                                                                                                                         \
    X(vkCmdEndRenderPass)                                                                                                                           \
    X(vkCmdBindPipeline)                                                                                                                            \
    X(vkCmdBindDescriptorSets)                                                                                                                      \
    X(vkCmdBindVertexBuffers)                                                                                                                       \
    X(vkCmdBindIndexBuffer)                                                                                                                         \
    X(vkCmdSetViewport)                                                                                                                             \
    X(vkCmdSetScissor)                                                                                                                              \
    X(vkCmdDraw)                                                                                                                                    \
    X(vkCmdDrawIndexed)                                                                                                                             \
    X(vkCmdClearAttachments)

#define VK_DECLARE(n) PFN_##n n = nullptr;
PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr = nullptr;
VK_GLOBAL(VK_DECLARE)
VK_INSTANCE(VK_DECLARE)
VK_DEBUG(VK_DECLARE)
VK_DEVICE(VK_DECLARE)

// The instance and the device chosen (once a process).
struct Instance {
    bool tried = false, ok = false;
    VkInstance instance = VK_NULL_HANDLE;
    VkDebugUtilsMessengerEXT messenger = VK_NULL_HANDLE;
    VkPhysicalDevice gpu = VK_NULL_HANDLE;
    VkPhysicalDeviceProperties props = {};
    VkPhysicalDeviceFeatures features = {};
    VkPhysicalDeviceMemoryProperties memory = {};
    uint32_t family = 0;
} vi;

// The validation layer's words (UJAPI_VK_VALIDATE=1), the first ones.
VKAPI_ATTR VkBool32 VKAPI_CALL said(VkDebugUtilsMessageSeverityFlagBitsEXT, VkDebugUtilsMessageTypeFlagsEXT,
                                    const VkDebugUtilsMessengerCallbackDataEXT *data, void *) {
    static int n = 0;
    if (n < 200) {
        n++;
        log("vulkan: %s", data->pMessage ? data->pMessage : "?");
    }
    return VK_FALSE;
}

bool has_extension(const std::vector<VkExtensionProperties> &list, const char *name) {
    for (auto &e : list) {
        if (std::strcmp(e.extensionName, name) == 0) {
            return true;
        }
    }
    return false;
}

bool start_instance() {
    if (vi.tried) {
        return vi.ok;
    }
    vi.tried = true;
    HMODULE m = LoadLibraryW(L"vulkan-1.dll");
    if (!m) {
        log("vulkan: no vulkan-1.dll");
        return false;
    }
    vkGetInstanceProcAddr = reinterpret_cast<PFN_vkGetInstanceProcAddr>(reinterpret_cast<void *>(GetProcAddress(m, "vkGetInstanceProcAddr")));
    if (!vkGetInstanceProcAddr) {
        return false;
    }
#define VK_LOAD_GLOBAL(n) n = reinterpret_cast<PFN_##n>(vkGetInstanceProcAddr(nullptr, #n));
    VK_GLOBAL(VK_LOAD_GLOBAL)
    if (!vkCreateInstance || !vkEnumerateInstanceExtensionProperties) {
        return false;
    }
    uint32_t n = 0;
    vkEnumerateInstanceExtensionProperties(nullptr, &n, nullptr);
    std::vector<VkExtensionProperties> exts(n);
    vkEnumerateInstanceExtensionProperties(nullptr, &n, exts.data());
    if (!has_extension(exts, VK_KHR_SURFACE_EXTENSION_NAME) || !has_extension(exts, VK_KHR_WIN32_SURFACE_EXTENSION_NAME)) {
        log("vulkan: no surfaces on windows");
        return false;
    }
    std::vector<const char *> want = {VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_WIN32_SURFACE_EXTENSION_NAME};
    std::vector<const char *> layers;
    char v[8] = {};
    bool validate = GetEnvironmentVariableA("UJAPI_VK_VALIDATE", v, sizeof v) && v[0] == '1';
    if (validate) {
        uint32_t ln = 0;
        vkEnumerateInstanceLayerProperties(&ln, nullptr);
        std::vector<VkLayerProperties> ls(ln);
        vkEnumerateInstanceLayerProperties(&ln, ls.data());
        for (auto &l : ls) {
            if (std::strcmp(l.layerName, "VK_LAYER_KHRONOS_validation") == 0) {
                layers.push_back("VK_LAYER_KHRONOS_validation");
            }
        }
        if (layers.empty()) {
            log("vulkan: no validation layer");
            validate = false;
        } else if (has_extension(exts, VK_EXT_DEBUG_UTILS_EXTENSION_NAME)) {
            want.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
        }
    }
    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "Warcraft III";
    app.pEngineName = "ujapi";
    app.apiVersion = VK_API_VERSION_1_1;
    VkInstanceCreateInfo ci = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ci.pApplicationInfo = &app;
    ci.enabledExtensionCount = static_cast<uint32_t>(want.size());
    ci.ppEnabledExtensionNames = want.data();
    ci.enabledLayerCount = static_cast<uint32_t>(layers.size());
    ci.ppEnabledLayerNames = layers.data();
    VkResult r = vkCreateInstance(&ci, nullptr, &vi.instance);
    if (r != VK_SUCCESS) {
        log("vulkan: no instance (%d)", r);
        return false;
    }
#define VK_LOAD_INSTANCE(n) n = reinterpret_cast<PFN_##n>(vkGetInstanceProcAddr(vi.instance, #n));
    VK_INSTANCE(VK_LOAD_INSTANCE)
    VK_DEBUG(VK_LOAD_INSTANCE)
    if (validate && vkCreateDebugUtilsMessengerEXT) {
        VkDebugUtilsMessengerCreateInfoEXT mi = {VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
        mi.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
        mi.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT |
                         VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT;
        mi.pfnUserCallback = said;
        vkCreateDebugUtilsMessengerEXT(vi.instance, &mi, nullptr, &vi.messenger);
        log("vulkan: validation on");
    }
    uint32_t pn = 0;
    vkEnumeratePhysicalDevices(vi.instance, &pn, nullptr);
    std::vector<VkPhysicalDevice> pds(pn);
    vkEnumeratePhysicalDevices(vi.instance, &pn, pds.data());
    // A discrete GPU first, then an integrated one, then what's left: with a
    // queue that draws, Vulkan 1.1 and swap chains.
    int best = -1;
    for (VkPhysicalDevice pd : pds) {
        VkPhysicalDeviceProperties p;
        vkGetPhysicalDeviceProperties(pd, &p);
        if (p.apiVersion < VK_API_VERSION_1_1) {
            continue;
        }
        uint32_t en = 0;
        vkEnumerateDeviceExtensionProperties(pd, nullptr, &en, nullptr);
        std::vector<VkExtensionProperties> de(en);
        vkEnumerateDeviceExtensionProperties(pd, nullptr, &en, de.data());
        if (!has_extension(de, VK_KHR_SWAPCHAIN_EXTENSION_NAME)) {
            continue;
        }
        uint32_t qn = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(pd, &qn, nullptr);
        std::vector<VkQueueFamilyProperties> qs(qn);
        vkGetPhysicalDeviceQueueFamilyProperties(pd, &qn, qs.data());
        int family = -1;
        for (uint32_t i = 0; i < qn; i++) {
            if (qs[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
                family = static_cast<int>(i);
                break;
            }
        }
        if (family < 0) {
            continue;
        }
        int score = p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 3 : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 2 : 1;
        if (score > best) {
            best = score;
            vi.gpu = pd;
            vi.props = p;
            vi.family = static_cast<uint32_t>(family);
        }
    }
    if (!vi.gpu) {
        log("vulkan: no device of Vulkan 1.1 that draws to a window");
        return false;
    }
    vkGetPhysicalDeviceFeatures(vi.gpu, &vi.features);
    vkGetPhysicalDeviceMemoryProperties(vi.gpu, &vi.memory);
    log("vulkan: %s (Vulkan %u.%u, driver 0x%x)", vi.props.deviceName, VK_API_VERSION_MAJOR(vi.props.apiVersion),
        VK_API_VERSION_MINOR(vi.props.apiVersion), vi.props.driverVersion);
    vi.ok = true;
    return true;
}

// A part of a block of memory.
struct Mem {
    VkDeviceMemory mem = VK_NULL_HANDLE;
    VkDeviceSize off = 0, size = 0;
    uint8_t *map = nullptr;
    int pool = -1, block = -1;
};

// Memory in blocks, each a memory type's (images apart from buffers): parts
// given out first-fit, given back joined to their free neighbours.
class Heap {
  public:
    VkDevice dev = VK_NULL_HANDLE;
    static const VkDeviceSize BLOCK = 64ull << 20;

    bool alloc(const VkMemoryRequirements &req, VkMemoryPropertyFlags want, bool image, Mem &out) {
        int type = -1;
        for (uint32_t i = 0; i < vi.memory.memoryTypeCount; i++) {
            if ((req.memoryTypeBits & (1u << i)) && (vi.memory.memoryTypes[i].propertyFlags & want) == want) {
                type = static_cast<int>(i);
                break;
            }
        }
        if (type < 0) {
            return false;
        }
        int p = -1;
        for (size_t i = 0; i < pools.size(); i++) {
            if (pools[i].type == type && pools[i].image == image) {
                p = static_cast<int>(i);
            }
        }
        if (p < 0) {
            pools.push_back({type, image, {}});
            p = static_cast<int>(pools.size() - 1);
        }
        Pool &pl = pools[p];
        for (size_t b = 0; b < pl.blocks.size(); b++) {
            if (take(pl.blocks[b], req, out)) {
                out.pool = p, out.block = static_cast<int>(b);
                return true;
            }
        }
        Block nb;
        nb.size = std::max(BLOCK, (req.size + req.alignment + 0xFFFF) & ~VkDeviceSize(0xFFFF));
        VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        ai.allocationSize = nb.size;
        ai.memoryTypeIndex = static_cast<uint32_t>(type);
        if (vkAllocateMemory(dev, &ai, nullptr, &nb.mem) != VK_SUCCESS) {
            log("vulkan: %llu MB of memory not had", static_cast<unsigned long long>(nb.size >> 20));
            return false;
        }
        if (vi.memory.memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) {
            void *m = nullptr;
            vkMapMemory(dev, nb.mem, 0, VK_WHOLE_SIZE, 0, &m);
            nb.map = static_cast<uint8_t *>(m);
        }
        nb.free[0] = nb.size;
        pl.blocks.push_back(nb);
        if (!take(pl.blocks.back(), req, out)) {
            return false;
        }
        out.pool = p, out.block = static_cast<int>(pl.blocks.size() - 1);
        return true;
    }

    void release(const Mem &m) {
        if (m.pool < 0) {
            return;
        }
        Block &b = pools[m.pool].blocks[m.block];
        VkDeviceSize off = m.off, size = m.size;
        auto next = b.free.lower_bound(off);
        if (next != b.free.end() && off + size == next->first) {
            size += next->second;
            next = b.free.erase(next);
        }
        if (next != b.free.begin()) {
            auto prev = std::prev(next);
            if (prev->first + prev->second == off) {
                prev->second += size;
                return;
            }
        }
        b.free[off] = size;
    }

    void destroy() {
        for (auto &p : pools) {
            for (auto &b : p.blocks) {
                vkFreeMemory(dev, b.mem, nullptr);
            }
        }
        pools.clear();
    }

  private:
    struct Block {
        VkDeviceMemory mem = VK_NULL_HANDLE;
        VkDeviceSize size = 0;
        uint8_t *map = nullptr;
        std::map<VkDeviceSize, VkDeviceSize> free;
    };
    struct Pool {
        int type;
        bool image;
        std::vector<Block> blocks;
    };
    std::vector<Pool> pools;

    static bool take(Block &b, const VkMemoryRequirements &req, Mem &out) {
        for (auto it = b.free.begin(); it != b.free.end(); ++it) {
            VkDeviceSize at = (it->first + req.alignment - 1) / req.alignment * req.alignment;
            VkDeviceSize end = it->first + it->second;
            if (at + req.size > end) {
                continue;
            }
            VkDeviceSize start = it->first;
            b.free.erase(it);
            if (at > start) {
                b.free[start] = at - start;
            }
            if (at + req.size < end) {
                b.free[at + req.size] = end - at - req.size;
            }
            // Given back whole: from the free part's start to its end.
            out.mem = b.mem;
            out.off = at;
            out.size = req.size;
            out.map = b.map ? b.map + at : nullptr;
            return true;
        }
        return false;
    }
};

class Vk;

// The GPU's object of a texture, a buffer, a render target: counted
// references (Texture's and Bytes' gpu, a frame's keep); the last given
// back, destroyed when the frames that used it are done.
struct Obj final : IUnknown {
    ULONG refs = 1;
    Vk *owner;
    VkImage image = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkBuffer buffer = VK_NULL_HANDLE;
    VkFramebuffer fb = VK_NULL_HANDLE;
    Mem mem;
    UINT w = 0, h = 0, levels = 1;
    VkFormat format = VK_FORMAT_UNDEFINED;
    explicit Obj(Vk *o);
    STDMETHOD_(HRESULT, QueryInterface)(REFIID, void **out) override {
        *out = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHOD_(ULONG, AddRef)() override { return ++refs; }
    STDMETHOD_(ULONG, Release)() override;
};

// A ring's chunk: host memory the GPU reads (vertices, indices, constants,
// pixels on their way).
struct Chunk {
    VkBuffer buf = VK_NULL_HANDLE;
    Mem mem;
    VkDeviceSize size = 0, at = 0;
};

// Bytes put in a ring: its chunk's buffer, the offset, where to write.
struct Put {
    VkBuffer buf;
    VkDeviceSize off;
    uint8_t *p;
    uint32_t chunk;
};

struct Ring {
    std::vector<Chunk> chunks;
    uint32_t current = 0;
};

const VkDeviceSize RING = 16ull << 20, UNIFORMS = 4ull << 20;
const uint32_t FRAMES = 2;
// U and the lights put together: their offsets apart.
const VkDeviceSize LIGHTS_AT = 1024;
const VkBufferUsageFlags RING_USE = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;

struct Slot {
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    VkSemaphore acquired = VK_NULL_HANDLE;
    bool begun = false, submitted = false;
    Ring ring, uniforms;
    // Cbuffer S (the shadow pass's and the picture's, the camera's) at 0
    // and 256.
    VkBuffer sbuf = VK_NULL_HANDLE;
    Mem smem;
    std::vector<VkDescriptorPool> pools;
    uint32_t pool = 0;
    std::vector<IUnknown *> keep;
    std::vector<Obj *> trash;
    // The draws' textures' sets and the passes' (a uniforms' chunk, which).
    std::map<std::array<uint64_t, 8>, VkDescriptorSet> tex_sets;
    std::map<std::pair<uint32_t, int>, VkDescriptorSet> pass_sets;
};

// A recorded draw or clear.
struct VCmd {
    bool clear;
    Clear c;
    VkPipeline pipe;
    DWORD fvf;
    UINT stride;
    Prim prim;
    VkDescriptorSet tex;
    VkBuffer vb, ib;
    VkDeviceSize voff, ioff;
    VkIndexType itype;
    bool indexed;
    uint32_t count, first;
    int32_t base;
    float vp[6];
    uint32_t uchunk, uoff;
    bool caster, water, ao;
};

// What a pipeline is made of.
struct PKey {
    DWORD fvf;
    UINT stride;
    uint32_t prim, blend, depth, raster, kind;
    bool operator<(const PKey &o) const {
        return std::tie(fvf, stride, prim, blend, depth, raster, kind) < std::tie(o.fvf, o.stride, o.prim, o.blend, o.depth, o.raster, o.kind);
    }
};
// Pipelines' kinds: the picture's (smooth, flat, the water's, flat
// water's), the depth passes'.
enum { K_MAIN, K_FLAT, K_WATER, K_FLAT_WATER, K_DEPTH };

class Vk final : public Backend {
  public:
    Device *d;
    ULONG life = 1;
    bool dead = false, broken = false;
    VkDevice dev = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    VkCommandPool cmd_pool = VK_NULL_HANDLE;
    Heap heap;
    Slot slots[FRAMES];
    uint32_t frame = 0;
    uint64_t batch = 1;
    VkFormat depth_format = VK_FORMAT_D24_UNORM_S8_UINT;
    bool bc = false;
    VkDeviceSize ubo_align = 256;

    // The swap chain.
    VkSwapchainKHR chain = VK_NULL_HANDLE;
    std::vector<VkImage> chain_images;
    std::vector<VkSemaphore> rendered;
    UINT win_w = 0, win_h = 0;
    bool chain_vsync = true, chain_stale = true;

    // The targets: the picture and its depth, the last picture with water,
    // the camera's depth (half), the occlusion (a quarter) and it blurred
    // (half), the sun's shadow map.
    Obj *back = nullptr, *zbuf = nullptr, *scene = nullptr, *dhalf = nullptr, *ao = nullptr, *ao_blur = nullptr, *smap = nullptr;
    Obj *white = nullptr, *waves = nullptr, *zeros = nullptr;

    VkRenderPass rp_main = VK_NULL_HANDLE, rp_depth = VK_NULL_HANDLE, rp_ao = VK_NULL_HANDLE, rp_blur = VK_NULL_HANDLE;
    VkDescriptorSetLayout set0 = VK_NULL_HANDLE, set1 = VK_NULL_HANDLE, set_ao = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE, layout_ao = VK_NULL_HANDLE;
    VkPipelineCache cache = VK_NULL_HANDLE;
    VkShaderModule mods[11] = {};
    VkPipeline ao_pipe = VK_NULL_HANDLE, blur_pipe = VK_NULL_HANDLE;
    std::map<PKey, VkPipeline> pipes;
    std::map<uint32_t, VkSampler> samplers;
    VkSampler linear = VK_NULL_HANDLE, cmp = VK_NULL_HANDLE, wsamp = VK_NULL_HANDLE;

    std::vector<VCmd> cmds;
    // The last U and lights put (the next draw's the same: not put again).
    U last_u;
    std::vector<LightC> last_l;
    bool have_u = false;
    uint32_t last_uchunk = 0, last_uoff = 0;

    explicit Vk(Device *dv) : d(dv) {}
    ~Vk() override {
        if (dev) {
            heap.destroy();
            vkDestroyDevice(dev, nullptr);
        }
    }

    void draw(const Draw &dr) override;
    void clear(const Clear &c) override;
    void present(bool vsync) override;
    void resize(UINT w, UINT h) override;
    void destroy() override;

    bool start();
    void unref() {
        if (--life == 0) {
            delete this;
        }
    }
    void trash(Obj *o) {
        if (dead) {
            free_obj(o);
        } else {
            slots[frame].trash.push_back(o);
        }
    }
    void free_obj(Obj *o) {
        if (o->fb) {
            vkDestroyFramebuffer(dev, o->fb, nullptr);
        }
        if (o->view) {
            vkDestroyImageView(dev, o->view, nullptr);
        }
        if (o->image) {
            vkDestroyImage(dev, o->image, nullptr);
        }
        if (o->buffer) {
            vkDestroyBuffer(dev, o->buffer, nullptr);
        }
        heap.release(o->mem);
        delete o;
        unref();
    }

    Slot &slot() { return slots[frame]; }
    VkCommandBuffer cmd() { return slots[frame].cmd; }
    void begin();
    void submit();
    void keep(IUnknown *o) {
        o->AddRef();
        slot().keep.push_back(o);
    }

    // Objects.
    Obj *image(UINT w, UINT h, UINT levels, VkFormat f, VkImageUsageFlags usage, VkImageAspectFlags aspect);
    Obj *buffer(VkDeviceSize size, VkBufferUsageFlags usage, VkMemoryPropertyFlags mem);
    bool framebuffer(Obj *o, VkRenderPass rp, std::initializer_list<VkImageView> views);
    void barrier(VkImage img, VkImageAspectFlags aspect, VkImageLayout from, VkImageLayout to, uint32_t levels = 1);
    bool targets(UINT w, UINT h);
    bool chain_make(bool vsync);
    void chain_free();

    // The rings: bytes put (aligned), their place.
    bool put(Ring &r, VkDeviceSize size, VkDeviceSize align, VkDeviceSize chunk_size, VkBufferUsageFlags usage, Put &out);
    Obj *texture(Texture *t);
    Obj *static_buffer(Bytes &b);
    void upload(Obj *o, const std::vector<const uint8_t *> &levels, const std::vector<UINT> &bytes, const std::vector<UINT> &rows);

    VkSampler sampler(uint32_t key);
    VkPipeline pipeline(const PKey &k);
    VkDescriptorSet allocate(VkDescriptorSetLayout l);
    VkDescriptorSet pass_set(uint32_t chunk, int depth_pass);
    VkDescriptorSet tex_set(Obj *const t[4], const VkSampler s[4]);
    void depth_pass(Obj *target, VkDeviceSize s_off);
    void ao_pass(const A &a);
    void free_all();
};

Obj::Obj(Vk *o) : owner(o) {
    o->life++;
}

ULONG Obj::Release() {
    ULONG r = --refs;
    if (r == 0) {
        owner->trash(this);
    }
    return r;
}

Obj *Vk::image(UINT w, UINT h, UINT levels, VkFormat f, VkImageUsageFlags usage, VkImageAspectFlags aspect) {
    Obj *o = new Obj(this);
    o->w = w, o->h = h, o->levels = levels, o->format = f;
    VkImageCreateInfo ii = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ii.imageType = VK_IMAGE_TYPE_2D;
    ii.format = f;
    ii.extent = {w, h, 1};
    ii.mipLevels = levels;
    ii.arrayLayers = 1;
    ii.samples = VK_SAMPLE_COUNT_1_BIT;
    ii.tiling = VK_IMAGE_TILING_OPTIMAL;
    ii.usage = usage;
    ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (vkCreateImage(dev, &ii, nullptr, &o->image) != VK_SUCCESS) {
        o->Release();
        return nullptr;
    }
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(dev, o->image, &req);
    if (!heap.alloc(req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, true, o->mem) || vkBindImageMemory(dev, o->image, o->mem.mem, o->mem.off) != VK_SUCCESS) {
        o->Release();
        return nullptr;
    }
    VkImageViewCreateInfo vc = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vc.image = o->image;
    vc.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vc.format = f;
    vc.subresourceRange = {aspect, 0, levels, 0, 1};
    if (vkCreateImageView(dev, &vc, nullptr, &o->view) != VK_SUCCESS) {
        o->Release();
        return nullptr;
    }
    return o;
}

Obj *Vk::buffer(VkDeviceSize size, VkBufferUsageFlags usage, VkMemoryPropertyFlags mem) {
    Obj *o = new Obj(this);
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = size;
    bi.usage = usage;
    bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(dev, &bi, nullptr, &o->buffer) != VK_SUCCESS) {
        o->Release();
        return nullptr;
    }
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(dev, o->buffer, &req);
    if (!heap.alloc(req, mem, false, o->mem) || vkBindBufferMemory(dev, o->buffer, o->mem.mem, o->mem.off) != VK_SUCCESS) {
        o->Release();
        return nullptr;
    }
    return o;
}

bool Vk::framebuffer(Obj *o, VkRenderPass rp, std::initializer_list<VkImageView> views) {
    VkFramebufferCreateInfo fi = {VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    fi.renderPass = rp;
    fi.attachmentCount = static_cast<uint32_t>(views.size());
    fi.pAttachments = views.begin();
    fi.width = o->w;
    fi.height = o->h;
    fi.layers = 1;
    return vkCreateFramebuffer(dev, &fi, nullptr, &o->fb) == VK_SUCCESS;
}

// Everything before done before everything after (a frame has few of
// these: passes, copies).
void Vk::barrier(VkImage img, VkImageAspectFlags aspect, VkImageLayout from, VkImageLayout to, uint32_t levels) {
    VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    b.oldLayout = from;
    b.newLayout = to;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = img;
    b.subresourceRange = {aspect, 0, levels, 0, 1};
    vkCmdPipelineBarrier(cmd(), VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
}

bool Vk::put(Ring &r, VkDeviceSize size, VkDeviceSize align, VkDeviceSize chunk_size, VkBufferUsageFlags usage, Put &out) {
    for (;;) {
        if (r.current < r.chunks.size()) {
            Chunk &c = r.chunks[r.current];
            VkDeviceSize at = (c.at + align - 1) / align * align;
            if (at + size <= c.size) {
                c.at = at + size;
                out = {c.buf, at, c.mem.map + at, r.current};
                return true;
            }
            r.current++;
            continue;
        }
        Chunk c;
        c.size = std::max(chunk_size, size);
        VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bi.size = c.size;
        bi.usage = usage;
        bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (vkCreateBuffer(dev, &bi, nullptr, &c.buf) != VK_SUCCESS) {
            return false;
        }
        VkMemoryRequirements req;
        vkGetBufferMemoryRequirements(dev, c.buf, &req);
        if (!heap.alloc(req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, false, c.mem) ||
            vkBindBufferMemory(dev, c.buf, c.mem.mem, c.mem.off) != VK_SUCCESS || !c.mem.map) {
            vkDestroyBuffer(dev, c.buf, nullptr);
            heap.release(c.mem);
            return false;
        }
        r.chunks.push_back(c);
    }
}

// Pixels copied from the ring into an image's levels (its layout: the
// shaders' before and after).
void Vk::upload(Obj *o, const std::vector<const uint8_t *> &levels, const std::vector<UINT> &bytes, const std::vector<UINT> &rows) {
    VkDeviceSize total = 0;
    for (UINT b : bytes) {
        total += (b + 15) & ~15u;
    }
    Put p;
    if (!put(slot().ring, total, 16, RING, RING_USE, p)) {
        return;
    }
    std::vector<VkBufferImageCopy> copies;
    VkDeviceSize at = 0;
    for (size_t i = 0; i < levels.size(); i++) {
        std::memcpy(p.p + at, levels[i], bytes[i]);
        VkBufferImageCopy c = {};
        c.bufferOffset = p.off + at;
        c.bufferRowLength = rows[i];
        c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, static_cast<uint32_t>(i), 0, 1};
        c.imageExtent = {std::max(o->w >> i, 1u), std::max(o->h >> i, 1u), 1};
        copies.push_back(c);
        at += (bytes[i] + 15) & ~15u;
    }
    barrier(o->image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, o->levels);
    vkCmdCopyBufferToImage(cmd(), p.buf, o->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, static_cast<uint32_t>(copies.size()), copies.data());
    barrier(o->image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, o->levels);
}

Obj *Vk::texture(Texture *t) {
    Obj *o = static_cast<Obj *>(t->gpu);
    if (o && !t->dirty) {
        if (t->batch != batch) {
            t->batch = batch;
            keep(o);
        }
        return o;
    }
    const Level &l0 = t->levels[0];
    VkFormat f = VK_FORMAT_B8G8R8A8_UNORM;
    if (bc && l0.w % 4 == 0 && l0.h % 4 == 0) {
        if (t->fmt == static_cast<D3DFORMAT>(MAKEFOURCC('D', 'X', 'T', '1'))) {
            f = VK_FORMAT_BC1_RGBA_UNORM_BLOCK;
        } else if (t->fmt == static_cast<D3DFORMAT>(MAKEFOURCC('D', 'X', 'T', '3'))) {
            f = VK_FORMAT_BC2_UNORM_BLOCK;
        } else if (t->fmt == static_cast<D3DFORMAT>(MAKEFOURCC('D', 'X', 'T', '5'))) {
            f = VK_FORMAT_BC3_UNORM_BLOCK;
        }
    }
    // Drawn in this batch as it was, or another size or format: a new copy
    // (the old kept while a frame draws it).
    if (o && (t->batch == batch || o->format != f || o->w != l0.w || o->h != l0.h || o->levels != t->levels.size())) {
        o->Release();
        t->gpu = o = nullptr;
    }
    if (!o) {
        o = image(l0.w, l0.h, static_cast<UINT>(t->levels.size()), f, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                  VK_IMAGE_ASPECT_COLOR_BIT);
        if (!o) {
            log("vulkan: a texture %ux%u (format 0x%x) not made", l0.w, l0.h, static_cast<unsigned>(t->fmt));
            t->dirty = false;
            return nullptr;
        }
        t->gpu = o;
    }
    std::vector<std::vector<uint8_t>> px;
    std::vector<const uint8_t *> data;
    std::vector<UINT> bytes, rows;
    px.reserve(t->levels.size());
    for (Level &l : t->levels) {
        l.ready();
        if (f == VK_FORMAT_B8G8R8A8_UNORM) {
            px.push_back(to_bgra(t->fmt, l.w, l.h, l.pitch, l.mem.data()));
            if (t->fog && shadows_on) {
                fog_only(px.back());
            }
            data.push_back(px.back().data());
            bytes.push_back(static_cast<UINT>(px.back().size()));
            rows.push_back(0);
        } else {
            UINT block = f == VK_FORMAT_BC1_RGBA_UNORM_BLOCK ? 8 : 16;
            data.push_back(l.mem.data());
            bytes.push_back(static_cast<UINT>(l.mem.size()));
            rows.push_back(l.pitch / block * 4);
        }
    }
    upload(o, data, bytes, rows);
    t->dirty = false;
    t->batch = batch;
    keep(o);
    return o;
}

Obj *Vk::static_buffer(Bytes &b) {
    Obj *o = static_cast<Obj *>(b.gpu);
    if (o && !b.dirty) {
        if (b.batch != batch) {
            b.batch = batch;
            keep(o);
        }
        return o;
    }
    VkDeviceSize size = (b.mem.size() + 3) & ~size_t(3);
    if (size == 0) {
        return nullptr;
    }
    if (o && (b.batch == batch || o->mem.size < size)) {
        o->Release();
        b.gpu = o = nullptr;
    }
    if (!o) {
        o = buffer(size, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                   VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (!o) {
            return nullptr;
        }
        b.gpu = o;
    }
    Put p;
    if (!put(slot().ring, size, 16, RING, RING_USE, p)) {
        return nullptr;
    }
    std::memcpy(p.p, b.mem.data(), b.mem.size());
    VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    vkCmdPipelineBarrier(cmd(), VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    VkBufferCopy c = {p.off, 0, b.mem.size()};
    vkCmdCopyBuffer(cmd(), p.buf, o->buffer, 1, &c);
    vkCmdPipelineBarrier(cmd(), VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    b.dirty = false;
    b.batch = batch;
    keep(o);
    return o;
}

// mag 3 | min 3 << 3 | mip 2 << 6 | u 3 << 8 | v 3 << 11 (gpu.cpp's)
VkSampler Vk::sampler(uint32_t key) {
    auto &s = samplers[key];
    if (s) {
        return s;
    }
    UINT mag = key & 7, min = key >> 3 & 7, mip = key >> 6 & 3;
    VkSamplerCreateInfo si = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter = mag >= 2 ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    si.minFilter = min >= 2 ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    si.mipmapMode = mip >= 2 ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    // Linear both ways: anisotropic, 16 times (as wc3-run).
    if (mag >= 2 && min >= 2 && vi.features.samplerAnisotropy) {
        si.anisotropyEnable = VK_TRUE;
        si.maxAnisotropy = std::min(16.0f, vi.props.limits.maxSamplerAnisotropy);
        si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    }
    auto address = [](UINT a) {
        return a == 2 || a == 5 ? VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT : a == 3 || a == 4 ? VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE
                                                                                         : VK_SAMPLER_ADDRESS_MODE_REPEAT;
    };
    si.addressModeU = address(key >> 8 & 7);
    si.addressModeV = address(key >> 11 & 7);
    si.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    si.maxLod = mip == 0 ? 0.25f : VK_LOD_CLAMP_NONE;
    vkCreateSampler(dev, &si, nullptr, &s);
    return s;
}

VkBlendFactor factor(UINT x) {
    switch (x) {
    case D3DBLEND_ZERO:
        return VK_BLEND_FACTOR_ZERO;
    case D3DBLEND_ONE:
        return VK_BLEND_FACTOR_ONE;
    case D3DBLEND_SRCCOLOR:
        return VK_BLEND_FACTOR_SRC_COLOR;
    case D3DBLEND_INVSRCCOLOR:
        return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
    case D3DBLEND_SRCALPHA:
        return VK_BLEND_FACTOR_SRC_ALPHA;
    case D3DBLEND_INVSRCALPHA:
        return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    case D3DBLEND_DESTALPHA:
        return VK_BLEND_FACTOR_DST_ALPHA;
    case D3DBLEND_INVDESTALPHA:
        return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
    case D3DBLEND_DESTCOLOR:
        return VK_BLEND_FACTOR_DST_COLOR;
    case D3DBLEND_INVDESTCOLOR:
        return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
    case D3DBLEND_SRCALPHASAT:
        return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
    default:
        return VK_BLEND_FACTOR_ONE;
    }
}

// Direct3D 11's alpha takes no colours (as gpu.cpp's).
VkBlendFactor alpha_of(VkBlendFactor f) {
    switch (f) {
    case VK_BLEND_FACTOR_SRC_COLOR:
        return VK_BLEND_FACTOR_SRC_ALPHA;
    case VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR:
        return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    case VK_BLEND_FACTOR_DST_COLOR:
        return VK_BLEND_FACTOR_DST_ALPHA;
    case VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR:
        return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
    default:
        return f;
    }
}

VkPipeline Vk::pipeline(const PKey &k) {
    auto it = pipes.find(k);
    if (it != pipes.end()) {
        return it->second;
    }
    VkPipeline &pipe = pipes[k];
    Layout l = Layout::of(k.fvf);
    bool depth_only = k.kind == K_DEPTH;
    // The shaders (mods: spirv.h's in start's order).
    bool flat = k.kind == K_FLAT || k.kind == K_FLAT_WATER, water = k.kind == K_WATER || k.kind == K_FLAT_WATER;
    VkShaderModule vs = depth_only ? mods[3] : flat ? mods[5] : mods[0];
    VkShaderModule ps = depth_only ? mods[4] : flat ? (water ? mods[7] : mods[6]) : (water ? mods[2] : mods[1]);
    VkPipelineShaderStageCreateInfo st[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}, {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}};
    st[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    st[0].module = vs;
    st[0].pName = depth_only ? "vs_shadow" : "vs";
    st[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    st[1].module = ps;
    st[1].pName = depth_only ? "ps_shadow" : water ? "ps_water" : "ps";

    // The vertex's inputs: its own (binding 0), the missing ones zeros
    // (binding 1, the same for every vertex).
    VkVertexInputBindingDescription binds[2] = {{0, k.stride, VK_VERTEX_INPUT_RATE_VERTEX}, {1, 0, VK_VERTEX_INPUT_RATE_VERTEX}};
    VkVertexInputAttributeDescription at[12];
    auto attr = [&](uint32_t loc, bool has, uint32_t off, VkFormat f) { at[loc] = {loc, has ? 0u : 1u, f, has ? off : 0u}; };
    attr(0, true, 0, l.rhw ? VK_FORMAT_R32G32B32A32_SFLOAT : VK_FORMAT_R32G32B32_SFLOAT);
    attr(1, l.normal >= 0 && !l.rhw, static_cast<uint32_t>(l.normal), VK_FORMAT_R32G32B32_SFLOAT);
    attr(2, l.diffuse >= 0, static_cast<uint32_t>(l.diffuse), VK_FORMAT_R8G8B8A8_UNORM);
    attr(3, l.specular >= 0, static_cast<uint32_t>(l.specular), VK_FORMAT_R8G8B8A8_UNORM);
    static const VkFormat tf[5] = {VK_FORMAT_R32G32B32A32_SFLOAT, VK_FORMAT_R32_SFLOAT, VK_FORMAT_R32G32_SFLOAT, VK_FORMAT_R32G32B32_SFLOAT,
                                   VK_FORMAT_R32G32B32A32_SFLOAT};
    for (uint32_t i = 0; i < 8; i++) {
        bool has = i < l.sets;
        attr(4 + i, has, has ? l.tex_at[i] : 0, has ? tf[l.tex_n[i]] : VK_FORMAT_R32G32B32A32_SFLOAT);
    }
    VkPipelineVertexInputStateCreateInfo vin = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    vin.vertexBindingDescriptionCount = 2;
    vin.pVertexBindingDescriptions = binds;
    vin.vertexAttributeDescriptionCount = 12;
    vin.pVertexAttributeDescriptions = at;

    VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    switch (k.prim) {
    case PRIM_LINES:
        ia.topology = VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
        break;
    case PRIM_LINE_STRIP:
        ia.topology = VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
        break;
    case PRIM_TRIANGLE_STRIP:
        ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
        break;
    default:
        ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    }
    VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = vp.scissorCount = 1;

    // cull 2 | wire 1 << 2 | bias 5 << 3: D3DCULL_CW culls the clockwise
    // (Direct3D's front), D3DCULL_CCW the counter-clockwise; the viewport's
    // height negative keeps Direct3D's sense of turning.
    VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.lineWidth = 1;
    rs.frontFace = VK_FRONT_FACE_CLOCKWISE;
    if (depth_only) {
        rs.polygonMode = VK_POLYGON_MODE_FILL;
        rs.cullMode = VK_CULL_MODE_NONE;
        rs.depthBiasEnable = VK_TRUE;
        rs.depthBiasSlopeFactor = 1.5f;
    } else {
        rs.polygonMode = (k.raster >> 2 & 1) && vi.features.fillModeNonSolid ? VK_POLYGON_MODE_LINE : VK_POLYGON_MODE_FILL;
        UINT cull = k.raster & 3;
        rs.cullMode = cull == 2 ? VK_CULL_MODE_FRONT_BIT : cull == 3 ? VK_CULL_MODE_BACK_BIT : VK_CULL_MODE_NONE;
        UINT bias = k.raster >> 3 & 31;
        rs.depthBiasEnable = bias ? VK_TRUE : VK_FALSE;
        rs.depthBiasConstantFactor = -static_cast<float>(bias);
    }
    VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    // enable 1 | func 4 << 1 | write 1 << 5
    VkPipelineDepthStencilStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    if (depth_only) {
        ds.depthTestEnable = ds.depthWriteEnable = VK_TRUE;
        ds.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
    } else {
        ds.depthTestEnable = k.depth & 1;
        ds.depthWriteEnable = (k.depth & 1) && (k.depth >> 5 & 1);
        UINT fn = k.depth >> 1 & 15;
        ds.depthCompareOp = static_cast<VkCompareOp>(fn >= 1 && fn <= 8 ? fn - 1 : 7);
    }

    // enable 1 | src 4 << 1 | dst 4 << 5 | op 3 << 9 | mask 4 << 12
    VkPipelineColorBlendAttachmentState cb = {};
    UINT src = k.blend >> 1 & 15, dst = k.blend >> 5 & 15, op = k.blend >> 9 & 7;
    VkBlendFactor s = factor(src), t = factor(dst);
    if (src == D3DBLEND_BOTHSRCALPHA) {
        s = VK_BLEND_FACTOR_SRC_ALPHA, t = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    } else if (src == D3DBLEND_BOTHINVSRCALPHA) {
        s = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, t = VK_BLEND_FACTOR_SRC_ALPHA;
    }
    VkBlendOp o = op == 2 ? VK_BLEND_OP_SUBTRACT : op == 3 ? VK_BLEND_OP_REVERSE_SUBTRACT : op == 4 ? VK_BLEND_OP_MIN : op == 5 ? VK_BLEND_OP_MAX
                                                                                                                            : VK_BLEND_OP_ADD;
    if (o == VK_BLEND_OP_MIN || o == VK_BLEND_OP_MAX) {
        s = t = VK_BLEND_FACTOR_ONE;
    }
    cb.blendEnable = k.blend & 1;
    cb.srcColorBlendFactor = s;
    cb.dstColorBlendFactor = t;
    cb.colorBlendOp = o;
    cb.srcAlphaBlendFactor = alpha_of(s);
    cb.dstAlphaBlendFactor = alpha_of(t);
    cb.alphaBlendOp = o;
    cb.colorWriteMask = k.blend >> 12 & 15;
    VkPipelineColorBlendStateCreateInfo blend = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    blend.attachmentCount = depth_only ? 0 : 1;
    blend.pAttachments = &cb;

    VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dy = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dy.dynamicStateCount = 2;
    dy.pDynamicStates = dyn;

    VkGraphicsPipelineCreateInfo pi = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    pi.stageCount = 2;
    pi.pStages = st;
    pi.pVertexInputState = &vin;
    pi.pInputAssemblyState = &ia;
    pi.pViewportState = &vp;
    pi.pRasterizationState = &rs;
    pi.pMultisampleState = &ms;
    pi.pDepthStencilState = &ds;
    pi.pColorBlendState = &blend;
    pi.pDynamicState = &dy;
    pi.layout = layout;
    pi.renderPass = depth_only ? rp_depth : rp_main;
    VkResult r = vkCreateGraphicsPipelines(dev, cache, 1, &pi, nullptr, &pipe);
    if (r != VK_SUCCESS) {
        log("vulkan: no pipeline for the vertex format 0x%lx (%d)", static_cast<unsigned long>(k.fvf), r);
        pipe = VK_NULL_HANDLE;
    }
    return pipe;
}

VkDescriptorSet Vk::allocate(VkDescriptorSetLayout l) {
    Slot &s = slot();
    for (;;) {
        if (s.pool >= s.pools.size()) {
            VkDescriptorPoolSize sizes[4] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 3 * 256},
                                             {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 256},
                                             {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 4 * 1024},
                                             {VK_DESCRIPTOR_TYPE_SAMPLER, 4 * 1024}};
            VkDescriptorPoolCreateInfo pi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
            pi.maxSets = 1024;
            pi.poolSizeCount = 4;
            pi.pPoolSizes = sizes;
            VkDescriptorPool p;
            if (vkCreateDescriptorPool(dev, &pi, nullptr, &p) != VK_SUCCESS) {
                return VK_NULL_HANDLE;
            }
            s.pools.push_back(p);
        }
        VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = s.pools[s.pool];
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &l;
        VkDescriptorSet set;
        if (vkAllocateDescriptorSets(dev, &ai, &set) == VK_SUCCESS) {
            return set;
        }
        s.pool++;
    }
}

// A draw's textures and samplers (set 1).
VkDescriptorSet Vk::tex_set(Obj *const t[4], const VkSampler smp[4]) {
    std::array<uint64_t, 8> key;
    for (int i = 0; i < 4; i++) {
        key[i] = reinterpret_cast<uintptr_t>(t[i]);
        key[4 + i] = reinterpret_cast<uint64_t>(smp[i]);
    }
    auto &set = slot().tex_sets[key];
    if (set) {
        return set;
    }
    set = allocate(set1);
    if (!set) {
        return set;
    }
    VkDescriptorImageInfo ii[4], si[4];
    VkWriteDescriptorSet w[8];
    for (uint32_t i = 0; i < 4; i++) {
        ii[i] = {VK_NULL_HANDLE, t[i]->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        si[i] = {smp[i], VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED};
        w[2 * i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, 2 * i, 0, 1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, &ii[i], nullptr, nullptr};
        w[2 * i + 1] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, 2 * i + 1, 0, 1, VK_DESCRIPTOR_TYPE_SAMPLER, &si[i], nullptr, nullptr};
    }
    vkUpdateDescriptorSets(dev, 8, w, 0, nullptr);
    return set;
}

// A pass's set 0: the constants (a uniforms' chunk, S) and, for the
// picture, the shadow map, the last picture, the camera's depth, the waves
// and the occlusion (a depth pass: white in their places, as what it draws
// into isn't read).
VkDescriptorSet Vk::pass_set(uint32_t chunk, int depth_pass) {
    Slot &s = slot();
    auto &set = s.pass_sets[{chunk, depth_pass}];
    if (set) {
        return set;
    }
    set = allocate(set0);
    if (!set) {
        return set;
    }
    VkBuffer ub = s.uniforms.chunks[chunk].buf;
    VkDescriptorBufferInfo bi[3] = {{ub, 0, sizeof(U)}, {ub, 0, sizeof(LightC) * 8}, {s.sbuf, 0, sizeof(S)}};
    auto v = [&](Obj *o) { return depth_pass ? white->view : o->view; };
    VkDescriptorImageInfo img[5] = {{VK_NULL_HANDLE, v(smap), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
                                    {VK_NULL_HANDLE, v(scene), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
                                    {VK_NULL_HANDLE, v(dhalf), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
                                    {VK_NULL_HANDLE, waves->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
                                    {VK_NULL_HANDLE, v(ao_blur), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}};
    VkDescriptorImageInfo smp[4] = {{cmp, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED},
                                    {linear, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED},
                                    {wsamp, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED},
                                    {linear, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED}};
    auto buf = [&](uint32_t b, VkDescriptorBufferInfo *i) {
        return VkWriteDescriptorSet{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, b, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC,
                                    nullptr, i, nullptr};
    };
    auto im = [&](uint32_t b, VkDescriptorImageInfo *i) {
        return VkWriteDescriptorSet{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, b, 0, 1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, i, nullptr, nullptr};
    };
    auto sm = [&](uint32_t b, VkDescriptorImageInfo *i) {
        return VkWriteDescriptorSet{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, b, 0, 1, VK_DESCRIPTOR_TYPE_SAMPLER, i, nullptr, nullptr};
    };
    VkWriteDescriptorSet w[12] = {buf(0, &bi[0]), buf(1, &bi[1]), buf(2, &bi[2]), im(3, &img[0]), sm(4, &smp[0]),  im(5, &img[1]),
                                  sm(6, &smp[1]), im(7, &img[2]), im(8, &img[3]), sm(9, &smp[2]), im(10, &img[4]), sm(11, &smp[3])};
    vkUpdateDescriptorSets(dev, 12, w, 0, nullptr);
    return set;
}

void Vk::begin() {
    Slot &s = slot();
    if (s.begun) {
        return;
    }
    if (s.submitted) {
        vkWaitForFences(dev, 1, &s.fence, VK_TRUE, UINT64_MAX);
        s.submitted = false;
    }
    vkResetFences(dev, 1, &s.fence);
    // What the frame used given back (the last references: into its trash,
    // destroyed now).
    std::vector<IUnknown *> keep;
    keep.swap(s.keep);
    for (IUnknown *k : keep) {
        k->Release();
    }
    std::vector<Obj *> trash;
    trash.swap(s.trash);
    for (Obj *o : trash) {
        free_obj(o);
    }
    for (VkDescriptorPool p : s.pools) {
        vkResetDescriptorPool(dev, p, 0);
    }
    s.pool = 0;
    s.tex_sets.clear();
    s.pass_sets.clear();
    for (Ring *r : {&s.ring, &s.uniforms}) {
        for (Chunk &c : r->chunks) {
            c.at = 0;
        }
        r->current = 0;
    }
    have_u = false;
    vkResetCommandBuffer(s.cmd, 0);
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(s.cmd, &bi);
    s.begun = true;
}

void Vk::draw(const Draw &dr) {
    // Points: Vulkan's size of a point is the shader's to say (none here).
    if (broken || dr.prim == PRIM_POINTS) {
        return;
    }
    begin();
    VCmd c = {};
    // The vertices and indices.
    if (dr.vbuf) {
        Obj *o = static_buffer(*dr.vbuf);
        if (!o) {
            return;
        }
        c.vb = o->buffer;
    } else {
        Put p;
        if (!put(slot().ring, dr.vbytes, 16, RING, RING_USE, p)) {
            return;
        }
        std::memcpy(p.p, dr.vdata, dr.vbytes);
        c.vb = p.buf, c.voff = p.off;
    }
    if (dr.indexed) {
        if (dr.ibuf) {
            Obj *o = static_buffer(*dr.ibuf);
            if (!o) {
                return;
            }
            c.ib = o->buffer;
        } else {
            Put p;
            if (!put(slot().ring, dr.ibytes, 16, RING, RING_USE, p)) {
                return;
            }
            std::memcpy(p.p, dr.idata, dr.ibytes);
            c.ib = p.buf, c.ioff = p.off;
        }
        c.itype = dr.wide ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16;
    }
    // Textures, samplers.
    Obj *t[4];
    VkSampler smp[4];
    for (int i = 0; i < 4; i++) {
        Obj *o = dr.tex[i] ? texture(dr.tex[i]) : nullptr;
        t[i] = o ? o : white;
        smp[i] = sampler(dr.smp[i]);
    }
    c.tex = tex_set(t, smp);
    if (!c.tex) {
        return;
    }
    // The constants: U and the lights together (the same as the last
    // draw's: theirs).
    bool same = have_u && std::memcmp(&last_u, dr.u, sizeof(U)) == 0 && last_l.size() == dr.ln &&
                (dr.ln == 0 || std::memcmp(last_l.data(), dr.lights, dr.ln * sizeof(LightC)) == 0);
    if (!same) {
        Put p;
        if (!put(slot().uniforms, LIGHTS_AT + sizeof(LightC) * 8, ubo_align, UNIFORMS, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, p)) {
            return;
        }
        std::memcpy(p.p, dr.u, sizeof(U));
        std::memcpy(p.p + LIGHTS_AT, dr.lights, dr.ln * sizeof(LightC));
        last_u = *dr.u;
        last_l.assign(dr.lights, dr.lights + dr.ln);
        have_u = true;
        last_uchunk = p.chunk;
        last_uoff = static_cast<uint32_t>(p.off);
    }
    c.uchunk = last_uchunk;
    c.uoff = last_uoff;
    uint32_t kind = dr.water ? (dr.flat ? K_FLAT_WATER : K_WATER) : dr.flat ? K_FLAT : K_MAIN;
    PKey k = {dr.fvf, dr.stride, static_cast<uint32_t>(dr.prim), dr.blend, dr.depth, dr.raster, kind};
    c.pipe = pipeline(k);
    if (!c.pipe) {
        return;
    }
    c.fvf = dr.fvf;
    c.stride = dr.stride;
    c.prim = dr.prim;
    c.indexed = dr.indexed;
    c.count = dr.count;
    c.first = dr.first;
    c.base = dr.base;
    std::memcpy(c.vp, dr.vp, sizeof c.vp);
    c.caster = dr.caster;
    c.water = dr.water;
    c.ao = dr.ao;
    cmds.push_back(c);
}

void Vk::clear(const Clear &k) {
    if (broken) {
        return;
    }
    begin();
    VCmd c = {};
    c.clear = true;
    c.c = k;
    cmds.push_back(c);
}

// A viewport as Direct3D's (y down): its height negative.
VkViewport viewport(float x, float y, float w, float h, float z0, float z1) {
    return {x, y + h, w, -h, z0, z1};
}

// The casters drawn into a depth map: depth only, as the sun (the shadow
// map) or the camera (the reflections' and the occlusion's) sees them (S
// at s_off); the alpha test's holes kept (leaves).
void Vk::depth_pass(Obj *target, VkDeviceSize s_off) {
    VkCommandBuffer cb = cmd();
    VkClearValue cv = {};
    cv.depthStencil = {1.0f, 0};
    VkRenderPassBeginInfo bi = {VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    bi.renderPass = rp_depth;
    bi.framebuffer = target->fb;
    bi.renderArea = {{0, 0}, {target->w, target->h}};
    bi.clearValueCount = 1;
    bi.pClearValues = &cv;
    vkCmdBeginRenderPass(cb, &bi, VK_SUBPASS_CONTENTS_INLINE);
    VkViewport vp = viewport(0, 0, static_cast<float>(target->w), static_cast<float>(target->h), 0, 1);
    vkCmdSetViewport(cb, 0, 1, &vp);
    VkRect2D sc = {{0, 0}, {target->w, target->h}};
    vkCmdSetScissor(cb, 0, 1, &sc);
    VkPipeline bound = VK_NULL_HANDLE;
    VkDescriptorSet b0 = VK_NULL_HANDLE, b1 = VK_NULL_HANDLE;
    uint32_t bu = ~0u;
    VkBuffer zb = zeros->buffer;
    for (const VCmd &c : cmds) {
        if (c.clear || !c.caster) {
            continue;
        }
        PKey k = {c.fvf, c.stride, static_cast<uint32_t>(c.prim), 0, 0, 0, K_DEPTH};
        VkPipeline p = pipeline(k);
        VkDescriptorSet s0 = p ? pass_set(c.uchunk, 1) : VK_NULL_HANDLE;
        if (!s0) {
            continue;
        }
        if (p != bound) {
            vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
            bound = p;
        }
        if (s0 != b0 || c.uoff != bu) {
            uint32_t offs[3] = {c.uoff, static_cast<uint32_t>(c.uoff + LIGHTS_AT), static_cast<uint32_t>(s_off)};
            vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &s0, 3, offs);
            b0 = s0, bu = c.uoff;
        }
        if (c.tex != b1) {
            vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 1, 1, &c.tex, 0, nullptr);
            b1 = c.tex;
        }
        VkBuffer vbs[2] = {c.vb, zb};
        VkDeviceSize offs[2] = {c.voff, 0};
        vkCmdBindVertexBuffers(cb, 0, 2, vbs, offs);
        if (c.indexed) {
            vkCmdBindIndexBuffer(cb, c.ib, c.ioff, c.itype);
            vkCmdDrawIndexed(cb, c.count, 1, c.first, c.base, 0);
        } else {
            vkCmdDraw(cb, c.count, 1, c.first, 0);
        }
    }
    vkCmdEndRenderPass(cb);
}

// The occlusion's two passes (the camera's depth drawn): it at a quarter of
// the picture, then blurred to half with the contact shadows.
void Vk::ao_pass(const A &a) {
    Put p;
    if (!put(slot().uniforms, sizeof(A), ubo_align, UNIFORMS, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, p)) {
        return;
    }
    std::memcpy(p.p, &a, sizeof a);
    VkCommandBuffer cb = cmd();
    struct {
        Obj *target;
        VkRenderPass rp;
        VkPipeline pipe;
        Obj *src;
    } passes[2] = {{ao, rp_ao, ao_pipe, white}, {ao_blur, rp_blur, blur_pipe, ao}};
    for (auto &ps : passes) {
        VkDescriptorSet set = allocate(set_ao);
        if (!set) {
            return;
        }
        VkDescriptorBufferInfo bi = {p.buf, p.off, sizeof(A)};
        VkDescriptorImageInfo ii[2] = {{VK_NULL_HANDLE, dhalf->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
                                       {VK_NULL_HANDLE, ps.src->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}};
        VkWriteDescriptorSet w[3] = {
            {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, 0, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, nullptr, &bi, nullptr},
            {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, 1, 0, 1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, &ii[0], nullptr, nullptr},
            {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, 2, 0, 1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, &ii[1], nullptr, nullptr}};
        vkUpdateDescriptorSets(dev, 3, w, 0, nullptr);
        VkRenderPassBeginInfo rb = {VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        rb.renderPass = ps.rp;
        rb.framebuffer = ps.target->fb;
        rb.renderArea = {{0, 0}, {ps.target->w, ps.target->h}};
        vkCmdBeginRenderPass(cb, &rb, VK_SUBPASS_CONTENTS_INLINE);
        VkViewport vp = viewport(0, 0, static_cast<float>(ps.target->w), static_cast<float>(ps.target->h), 0, 1);
        vkCmdSetViewport(cb, 0, 1, &vp);
        VkRect2D sc = {{0, 0}, {ps.target->w, ps.target->h}};
        vkCmdSetScissor(cb, 0, 1, &sc);
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, ps.pipe);
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_ao, 0, 1, &set, 0, nullptr);
        vkCmdDraw(cb, 3, 1, 0, 0);
        vkCmdEndRenderPass(cb);
    }
}

void Vk::submit() {
    if (!cmds.empty() && !broken) {
        begin();
        VkCommandBuffer cb = cmd();
        bool casters = false, water = false, aod = false;
        for (const VCmd &c : cmds) {
            casters |= c.caster;
            water |= c.water;
            aod |= c.ao;
        }
        Plan p = plan(world, casters, water, aod);
        Slot &s = slot();
        // S: the shadow pass's and the picture's at 0, the camera's at 256.
        std::memcpy(s.smem.map, &p.sc, sizeof(S));
        std::memcpy(s.smem.map + 256, &p.cam, sizeof(S));
        if (p.camera) {
            depth_pass(dhalf, 256);
        }
        if (p.sc.on[1]) {
            ao_pass(p.a);
        }
        if (p.sc.on[0]) {
            depth_pass(smap, 0);
        }
        // The picture.
        VkRenderPassBeginInfo bi = {VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        bi.renderPass = rp_main;
        bi.framebuffer = back->fb;
        bi.renderArea = {{0, 0}, {width, height}};
        vkCmdBeginRenderPass(cb, &bi, VK_SUBPASS_CONTENTS_INLINE);
        VkRect2D whole = {{0, 0}, {width, height}};
        vkCmdSetScissor(cb, 0, 1, &whole);
        VkPipeline bound = VK_NULL_HANDLE;
        VkDescriptorSet b0 = VK_NULL_HANDLE, b1 = VK_NULL_HANDLE;
        uint32_t bu = ~0u;
        float bvp[6] = {-1, -1, -1, -1, -1, -1};
        VkBuffer zb = zeros->buffer;
        for (const VCmd &c : cmds) {
            if (c.clear) {
                const Clear &k = c.c;
                VkClearAttachment at[2];
                uint32_t n = 0;
                if (k.target) {
                    at[n] = {VK_IMAGE_ASPECT_COLOR_BIT, 0, {}};
                    std::memcpy(at[n].clearValue.color.float32, k.color, sizeof k.color);
                    n++;
                }
                if (k.zbuffer || k.stencil) {
                    VkImageAspectFlags a = (k.zbuffer ? VkImageAspectFlags(VK_IMAGE_ASPECT_DEPTH_BIT) : 0) | (k.stencil ? VkImageAspectFlags(VK_IMAGE_ASPECT_STENCIL_BIT) : 0);
                    at[n] = {a, 0, {}};
                    at[n].clearValue.depthStencil = {k.z, 0};
                    n++;
                }
                VkClearRect r = {{{k.x0, k.y0}, {static_cast<uint32_t>(k.x1 - k.x0), static_cast<uint32_t>(k.y1 - k.y0)}}, 0, 1};
                if (n && k.x1 > k.x0 && k.y1 > k.y0) {
                    vkCmdClearAttachments(cb, n, at, 1, &r);
                }
                continue;
            }
            VkDescriptorSet s0 = pass_set(c.uchunk, 0);
            if (!s0) {
                continue;
            }
            if (c.pipe != bound) {
                vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, c.pipe);
                bound = c.pipe;
            }
            if (s0 != b0 || c.uoff != bu) {
                uint32_t offs[3] = {c.uoff, static_cast<uint32_t>(c.uoff + LIGHTS_AT), 0};
                vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &s0, 3, offs);
                b0 = s0, bu = c.uoff;
            }
            if (c.tex != b1) {
                vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 1, 1, &c.tex, 0, nullptr);
                b1 = c.tex;
            }
            if (std::memcmp(bvp, c.vp, sizeof bvp) != 0) {
                VkViewport vp = viewport(c.vp[0], c.vp[1], c.vp[2], c.vp[3], c.vp[4], c.vp[5]);
                vkCmdSetViewport(cb, 0, 1, &vp);
                std::memcpy(bvp, c.vp, sizeof bvp);
            }
            VkBuffer vbs[2] = {c.vb, zb};
            VkDeviceSize offs[2] = {c.voff, 0};
            vkCmdBindVertexBuffers(cb, 0, 2, vbs, offs);
            if (c.indexed) {
                vkCmdBindIndexBuffer(cb, c.ib, c.ioff, c.itype);
                vkCmdDrawIndexed(cb, c.count, 1, c.first, c.base, 0);
            } else {
                vkCmdDraw(cb, c.count, 1, c.first, 0);
            }
        }
        vkCmdEndRenderPass(cb);
        if (water && scene->w == back->w && scene->h == back->h) {
            // The picture the water's reflections take their colours from,
            // the next frame.
            barrier(back->image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
            barrier(scene->image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
            VkImageCopy ic = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {width, height, 1}};
            vkCmdCopyImage(cb, back->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, scene->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &ic);
            barrier(scene->image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            barrier(back->image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        }
    }
    cmds.clear();
    world = World();
    batch++;
}

void Vk::chain_free() {
    for (VkSemaphore s : rendered) {
        vkDestroySemaphore(dev, s, nullptr);
    }
    rendered.clear();
    chain_images.clear();
    if (chain) {
        vkDestroySwapchainKHR(dev, chain, nullptr);
        chain = VK_NULL_HANDLE;
    }
}

// The swap chain of the window's client size (false: none, minimized).
bool Vk::chain_make(bool vsync) {
    RECT r;
    GetClientRect(d->window, &r);
    UINT w = r.right - r.left, h = r.bottom - r.top;
    if (w == 0 || h == 0) {
        return false;
    }
    if (chain && !chain_stale && w == win_w && h == win_h && vsync == chain_vsync) {
        return true;
    }
    vkDeviceWaitIdle(dev);
    VkSurfaceCapabilitiesKHR caps;
    vkGetPhysicalDeviceSurfaceCapabilitiesKHR(vi.gpu, surface, &caps);
    if (!(caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT)) {
        log("vulkan: the window's images can't be copied to");
        broken = true;
        return false;
    }
    uint32_t fn = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(vi.gpu, surface, &fn, nullptr);
    std::vector<VkSurfaceFormatKHR> fs(fn);
    vkGetPhysicalDeviceSurfaceFormatsKHR(vi.gpu, surface, &fn, fs.data());
    VkSurfaceFormatKHR f = fs.empty() ? VkSurfaceFormatKHR{VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR} : fs[0];
    for (auto &x : fs) {
        if (x.format == VK_FORMAT_B8G8R8A8_UNORM || x.format == VK_FORMAT_R8G8B8A8_UNORM) {
            f = x;
            break;
        }
    }
    uint32_t pn = 0;
    vkGetPhysicalDeviceSurfacePresentModesKHR(vi.gpu, surface, &pn, nullptr);
    std::vector<VkPresentModeKHR> pm(pn);
    vkGetPhysicalDeviceSurfacePresentModesKHR(vi.gpu, surface, &pn, pm.data());
    VkPresentModeKHR mode = VK_PRESENT_MODE_FIFO_KHR;
    if (!vsync) {
        for (VkPresentModeKHR m : pm) {
            if (m == VK_PRESENT_MODE_IMMEDIATE_KHR) {
                mode = m;
            } else if (m == VK_PRESENT_MODE_MAILBOX_KHR && mode != VK_PRESENT_MODE_IMMEDIATE_KHR) {
                mode = m;
            }
        }
    }
    VkExtent2D ext = caps.currentExtent.width != 0xFFFFFFFF ? caps.currentExtent : VkExtent2D{w, h};
    if (ext.width == 0 || ext.height == 0) {
        return false;
    }
    VkSwapchainCreateInfoKHR ci = {VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    ci.surface = surface;
    ci.minImageCount = std::max(caps.minImageCount, 2u);
    if (caps.maxImageCount && ci.minImageCount > caps.maxImageCount) {
        ci.minImageCount = caps.maxImageCount;
    }
    ci.imageFormat = f.format;
    ci.imageColorSpace = f.colorSpace;
    ci.imageExtent = ext;
    ci.imageArrayLayers = 1;
    ci.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    ci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ci.preTransform = caps.currentTransform;
    ci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    if (!(caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR)) {
        ci.compositeAlpha = static_cast<VkCompositeAlphaFlagBitsKHR>(caps.supportedCompositeAlpha & (~caps.supportedCompositeAlpha + 1));
    }
    ci.presentMode = mode;
    ci.clipped = VK_TRUE;
    ci.oldSwapchain = chain;
    VkSwapchainKHR made;
    VkResult res = vkCreateSwapchainKHR(dev, &ci, nullptr, &made);
    chain_free();
    if (res != VK_SUCCESS) {
        log("vulkan: no swap chain %ux%u (%d)", ext.width, ext.height, res);
        return false;
    }
    chain = made;
    uint32_t n = 0;
    vkGetSwapchainImagesKHR(dev, chain, &n, nullptr);
    chain_images.resize(n);
    vkGetSwapchainImagesKHR(dev, chain, &n, chain_images.data());
    VkSemaphoreCreateInfo si = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    rendered.resize(n);
    for (auto &s : rendered) {
        vkCreateSemaphore(dev, &si, nullptr, &s);
    }
    win_w = ext.width;
    win_h = ext.height;
    chain_vsync = vsync;
    chain_stale = false;
    log("vulkan: swap chain %ux%u, %u images, format %d, present mode %d", win_w, win_h, n, f.format, mode);
    return true;
}

void Vk::present(bool vsync) {
    if (broken) {
        return;
    }
    begin();
    submit();
    Slot &s = slot();
    VkCommandBuffer cb = s.cmd;
    uint32_t index = 0;
    bool shown = false;
    if (chain_make(vsync)) {
        VkResult r = vkAcquireNextImageKHR(dev, chain, UINT64_MAX, s.acquired, VK_NULL_HANDLE, &index);
        if (r == VK_ERROR_OUT_OF_DATE_KHR) {
            chain_stale = true;
        } else if (r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR) {
            shown = true;
            if (r == VK_SUBOPTIMAL_KHR) {
                chain_stale = true;
            }
        }
    }
    if (shown) {
        // The picture stretched onto the window's image.
        VkImage img = chain_images[index];
        barrier(back->image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        barrier(img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkImageBlit b = {};
        b.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        b.srcOffsets[1] = {static_cast<int32_t>(width), static_cast<int32_t>(height), 1};
        b.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        b.dstOffsets[1] = {static_cast<int32_t>(win_w), static_cast<int32_t>(win_h), 1};
        vkCmdBlitImage(cb, back->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b, VK_FILTER_LINEAR);
        barrier(img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
        barrier(back->image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    }
    vkEndCommandBuffer(cb);
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
    VkPipelineStageFlags wait = VK_PIPELINE_STAGE_TRANSFER_BIT;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cb;
    if (shown) {
        si.waitSemaphoreCount = 1;
        si.pWaitSemaphores = &s.acquired;
        si.pWaitDstStageMask = &wait;
        si.signalSemaphoreCount = 1;
        si.pSignalSemaphores = &rendered[index];
    }
    VkResult r = vkQueueSubmit(queue, 1, &si, s.fence);
    s.begun = false;
    if (r != VK_SUCCESS) {
        log("vulkan: the frame not submitted (%d): nothing drawn from now", r);
        broken = true;
        return;
    }
    s.submitted = true;
    if (shown) {
        VkPresentInfoKHR pi = {VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
        pi.waitSemaphoreCount = 1;
        pi.pWaitSemaphores = &rendered[index];
        pi.swapchainCount = 1;
        pi.pSwapchains = &chain;
        pi.pImageIndices = &index;
        VkResult pr = vkQueuePresentKHR(queue, &pi);
        if (pr == VK_ERROR_OUT_OF_DATE_KHR || pr == VK_SUBOPTIMAL_KHR) {
            chain_stale = true;
        }
    }
    frame = (frame + 1) % FRAMES;
}

// The targets of the game's size (as gpu.cpp's: what an effect that's off
// needs is 1 by 1), cleared, in the layouts the passes keep them in.
bool Vk::targets(UINT w, UINT h) {
    for (Obj **o : {&back, &zbuf, &scene, &dhalf, &ao, &ao_blur}) {
        if (*o) {
            (*o)->Release();
            *o = nullptr;
        }
    }
    width = w;
    height = h;
    const VkImageUsageFlags color = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    back = image(w, h, 1, VK_FORMAT_B8G8R8A8_UNORM, color | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
    zbuf = image(w, h, 1, depth_format, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                 VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT);
    UINT sw = reflections_on ? w : 1, sh = reflections_on ? h : 1;
    scene = image(sw, sh, 1, VK_FORMAT_B8G8R8A8_UNORM, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
    UINT dw = camera_depth() ? std::max(w / 2, 1u) : 1, dh = camera_depth() ? std::max(h / 2, 1u) : 1;
    dhalf = image(dw, dh, 1, VK_FORMAT_D32_SFLOAT,
                  VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_ASPECT_DEPTH_BIT);
    bool aon = ssao_on || contact_on;
    ao = image(aon ? std::max(w / 4, 1u) : 1, aon ? std::max(h / 4, 1u) : 1, 1, VK_FORMAT_R8_UNORM, color, VK_IMAGE_ASPECT_COLOR_BIT);
    ao_blur = image(aon ? std::max(w / 2, 1u) : 1, aon ? std::max(h / 2, 1u) : 1, 1, VK_FORMAT_R8G8_UNORM, color, VK_IMAGE_ASPECT_COLOR_BIT);
    if (!back || !zbuf || !scene || !dhalf || !ao || !ao_blur) {
        log("vulkan: the targets %ux%u not made", w, h);
        return false;
    }
    if (!framebuffer(back, rp_main, {back->view, zbuf->view}) || !framebuffer(dhalf, rp_depth, {dhalf->view}) ||
        !framebuffer(ao, rp_ao, {ao->view}) || !framebuffer(ao_blur, rp_blur, {ao_blur->view})) {
        log("vulkan: the targets' framebuffers not made");
        return false;
    }
    begin();
    VkCommandBuffer cb = cmd();
    auto clear_color = [&](Obj *o, float v, VkImageLayout to) {
        barrier(o->image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkClearColorValue c = {{v, v, v, 1}};
        VkImageSubresourceRange r = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdClearColorImage(cb, o->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &c, 1, &r);
        barrier(o->image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, to);
    };
    auto clear_depth = [&](Obj *o, VkImageAspectFlags aspect, VkImageLayout to) {
        barrier(o->image, aspect, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkClearDepthStencilValue c = {1.0f, 0};
        VkImageSubresourceRange r = {aspect, 0, 1, 0, 1};
        vkCmdClearDepthStencilImage(cb, o->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &c, 1, &r);
        barrier(o->image, aspect, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, to);
    };
    clear_color(back, 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    clear_depth(zbuf, VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
    clear_color(scene, 0, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    clear_depth(dhalf, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    clear_color(ao, 1, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    clear_color(ao_blur, 1, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    // The pass sets name the old targets.
    slot().pass_sets.clear();
    return true;
}

void Vk::resize(UINT w, UINT h) {
    if (broken) {
        return;
    }
    begin();
    submit();
    if (!targets(w, h)) {
        broken = true;
    }
}

// A render pass of one subpass: its colour and depth (VK_FORMAT_UNDEFINED:
// none) kept from before (load) or cleared and drawn whole, left in these
// layouts; everything before it done before it, everything in it before
// what's after.
VkRenderPass render_pass(VkDevice dev, VkFormat color, VkFormat depth, bool load, VkImageLayout color_layout, VkImageLayout depth_layout) {
    VkAttachmentDescription at[2] = {};
    uint32_t n = 0;
    VkAttachmentReference cref = {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL}, dref = {0, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
    VkSubpassDescription sp = {};
    sp.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    if (color != VK_FORMAT_UNDEFINED) {
        at[n].format = color;
        at[n].samples = VK_SAMPLE_COUNT_1_BIT;
        at[n].loadOp = load ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        at[n].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        at[n].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        at[n].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        at[n].initialLayout = load ? color_layout : VK_IMAGE_LAYOUT_UNDEFINED;
        at[n].finalLayout = color_layout;
        cref.attachment = n++;
        sp.colorAttachmentCount = 1;
        sp.pColorAttachments = &cref;
    }
    if (depth != VK_FORMAT_UNDEFINED) {
        at[n].format = depth;
        at[n].samples = VK_SAMPLE_COUNT_1_BIT;
        at[n].loadOp = load ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR;
        at[n].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        at[n].stencilLoadOp = load ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        at[n].stencilStoreOp = load ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE;
        at[n].initialLayout = load ? depth_layout : VK_IMAGE_LAYOUT_UNDEFINED;
        at[n].finalLayout = depth_layout;
        dref.attachment = n++;
        sp.pDepthStencilAttachment = &dref;
    }
    VkSubpassDependency dep[2] = {};
    dep[0].srcSubpass = VK_SUBPASS_EXTERNAL;
    dep[0].dstSubpass = 0;
    dep[1].srcSubpass = 0;
    dep[1].dstSubpass = VK_SUBPASS_EXTERNAL;
    for (auto &x : dep) {
        x.srcStageMask = x.dstStageMask = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
        x.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
        x.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    }
    VkRenderPassCreateInfo ri = {VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    ri.attachmentCount = n;
    ri.pAttachments = at;
    ri.subpassCount = 1;
    ri.pSubpasses = &sp;
    ri.dependencyCount = 2;
    ri.pDependencies = dep;
    VkRenderPass rp = VK_NULL_HANDLE;
    vkCreateRenderPass(dev, &ri, nullptr, &rp);
    return rp;
}

VkShaderModule module_of(VkDevice dev, const uint32_t *code, size_t bytes) {
    VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    ci.codeSize = bytes;
    ci.pCode = code;
    VkShaderModule m = VK_NULL_HANDLE;
    vkCreateShaderModule(dev, &ci, nullptr, &m);
    return m;
}

bool Vk::start() {
    VkWin32SurfaceCreateInfoKHR sci = {VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR};
    sci.hinstance = GetModuleHandleW(nullptr);
    sci.hwnd = d->window;
    if (vkCreateWin32SurfaceKHR(vi.instance, &sci, nullptr, &surface) != VK_SUCCESS) {
        log("vulkan: no surface on the window");
        return false;
    }
    VkBool32 can = VK_FALSE;
    vkGetPhysicalDeviceSurfaceSupportKHR(vi.gpu, vi.family, surface, &can);
    if (!can) {
        log("vulkan: the device's queue doesn't show on the window");
        return false;
    }
    float prio = 1;
    VkDeviceQueueCreateInfo qi = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qi.queueFamilyIndex = vi.family;
    qi.queueCount = 1;
    qi.pQueuePriorities = &prio;
    VkPhysicalDeviceFeatures f = {};
    f.samplerAnisotropy = vi.features.samplerAnisotropy;
    f.textureCompressionBC = vi.features.textureCompressionBC;
    f.fillModeNonSolid = vi.features.fillModeNonSolid;
    const char *ext = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
    VkDeviceCreateInfo di = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    di.queueCreateInfoCount = 1;
    di.pQueueCreateInfos = &qi;
    di.enabledExtensionCount = 1;
    di.ppEnabledExtensionNames = &ext;
    di.pEnabledFeatures = &f;
    VkResult r = vkCreateDevice(vi.gpu, &di, nullptr, &dev);
    if (r != VK_SUCCESS) {
        log("vulkan: no device (%d)", r);
        dev = VK_NULL_HANDLE;
        return false;
    }
#define VK_LOAD_DEVICE(n) n = reinterpret_cast<PFN_##n>(vkGetDeviceProcAddr(dev, #n));
    VK_DEVICE(VK_LOAD_DEVICE)
    vkGetDeviceQueue(dev, vi.family, 0, &queue);
    heap.dev = dev;
    bc = vi.features.textureCompressionBC;
    ubo_align = std::max<VkDeviceSize>(vi.props.limits.minUniformBufferOffsetAlignment, 16);
    VkFormatProperties fp;
    vkGetPhysicalDeviceFormatProperties(vi.gpu, VK_FORMAT_D24_UNORM_S8_UINT, &fp);
    if (!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)) {
        depth_format = VK_FORMAT_D32_SFLOAT_S8_UINT;
    }

    VkCommandPoolCreateInfo pi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pi.queueFamilyIndex = vi.family;
    vkCreateCommandPool(dev, &pi, nullptr, &cmd_pool);
    for (Slot &s : slots) {
        VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        ai.commandPool = cmd_pool;
        ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        ai.commandBufferCount = 1;
        vkAllocateCommandBuffers(dev, &ai, &s.cmd);
        VkFenceCreateInfo fi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        vkCreateFence(dev, &fi, nullptr, &s.fence);
        VkSemaphoreCreateInfo si = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        vkCreateSemaphore(dev, &si, nullptr, &s.acquired);
        VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bi.size = 512;
        bi.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
        vkCreateBuffer(dev, &bi, nullptr, &s.sbuf);
        VkMemoryRequirements req;
        vkGetBufferMemoryRequirements(dev, s.sbuf, &req);
        if (!heap.alloc(req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, false, s.smem) || !s.smem.map) {
            return false;
        }
        vkBindBufferMemory(dev, s.sbuf, s.smem.mem, s.smem.off);
        std::memset(s.smem.map, 0, 512);
    }
    VkPipelineCacheCreateInfo ci = {VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    vkCreatePipelineCache(dev, &ci, nullptr, &cache);

    rp_main = render_pass(dev, VK_FORMAT_B8G8R8A8_UNORM, depth_format, true, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                          VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
    rp_depth = render_pass(dev, VK_FORMAT_UNDEFINED, VK_FORMAT_D32_SFLOAT, false, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    rp_ao = render_pass(dev, VK_FORMAT_R8_UNORM, VK_FORMAT_UNDEFINED, false, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_UNDEFINED);
    rp_blur = render_pass(dev, VK_FORMAT_R8G8_UNORM, VK_FORMAT_UNDEFINED, false, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_UNDEFINED);
    if (!rp_main || !rp_depth || !rp_ao || !rp_blur) {
        log("vulkan: the render passes not made");
        return false;
    }

    // Set 0 (tools/spirv.cpp's FFP): U, the lights, S; the shadow map and
    // its sampler, the last picture and its, the camera's depth, the waves
    // and theirs, the occlusion and its. Set 1: a draw's 4 textures and
    // samplers. The occlusion's: A, the depth, its source.
    const VkShaderStageFlags both = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    const VkDescriptorType t0[12] = {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC,
                                     VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
                                     VK_DESCRIPTOR_TYPE_SAMPLER,                VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
                                     VK_DESCRIPTOR_TYPE_SAMPLER,                VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
                                     VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,          VK_DESCRIPTOR_TYPE_SAMPLER,
                                     VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,          VK_DESCRIPTOR_TYPE_SAMPLER};
    VkDescriptorSetLayoutBinding b0[12];
    for (uint32_t i = 0; i < 12; i++) {
        b0[i] = {i, t0[i], 1, both, nullptr};
    }
    VkDescriptorSetLayoutBinding b1[8];
    for (uint32_t i = 0; i < 8; i++) {
        b1[i] = {i, i & 1 ? VK_DESCRIPTOR_TYPE_SAMPLER : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, both, nullptr};
    }
    VkDescriptorSetLayoutBinding ba[3] = {{0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, both, nullptr},
                                          {1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, both, nullptr},
                                          {2, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, both, nullptr}};
    auto set_layout = [&](VkDescriptorSetLayoutBinding *b, uint32_t n, VkDescriptorSetLayout &out) {
        VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        li.bindingCount = n;
        li.pBindings = b;
        return vkCreateDescriptorSetLayout(dev, &li, nullptr, &out) == VK_SUCCESS;
    };
    if (!set_layout(b0, 12, set0) || !set_layout(b1, 8, set1) || !set_layout(ba, 3, set_ao)) {
        return false;
    }
    VkDescriptorSetLayout sets[2] = {set0, set1};
    VkPipelineLayoutCreateInfo li = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    li.setLayoutCount = 2;
    li.pSetLayouts = sets;
    vkCreatePipelineLayout(dev, &li, nullptr, &layout);
    li.setLayoutCount = 1;
    li.pSetLayouts = &set_ao;
    vkCreatePipelineLayout(dev, &li, nullptr, &layout_ao);

    const struct {
        const uint32_t *code;
        size_t bytes;
    } code[11] = {{FFP_VS, sizeof FFP_VS},   {FFP_PS, sizeof FFP_PS},           {FFP_WATER, sizeof FFP_WATER},
                  {FFP_SHADOW_VS, sizeof FFP_SHADOW_VS}, {FFP_SHADOW_PS, sizeof FFP_SHADOW_PS}, {FLAT_VS, sizeof FLAT_VS},
                  {FLAT_PS, sizeof FLAT_PS}, {FLAT_WATER, sizeof FLAT_WATER},   {AO_VS, sizeof AO_VS},
                  {AO_PS, sizeof AO_PS},     {BLUR_PS, sizeof BLUR_PS}};
    for (int i = 0; i < 11; i++) {
        mods[i] = module_of(dev, code[i].code, code[i].bytes);
        if (!mods[i]) {
            log("vulkan: shader %d not made", i);
            return false;
        }
    }
    // The occlusion's two (a triangle over the target).
    for (int i = 0; i < 2; i++) {
        VkPipelineShaderStageCreateInfo st[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO},
                                                 {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}};
        st[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
        st[0].module = mods[8];
        st[0].pName = "vs";
        st[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        st[1].module = mods[9 + i];
        st[1].pName = i == 0 ? "fs_ao" : "fs_blur";
        VkPipelineVertexInputStateCreateInfo vin = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        vp.viewportCount = vp.scissorCount = 1;
        VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        rs.lineWidth = 1;
        VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineDepthStencilStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
        VkPipelineColorBlendAttachmentState cb = {};
        cb.colorWriteMask = 15;
        VkPipelineColorBlendStateCreateInfo bl = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        bl.attachmentCount = 1;
        bl.pAttachments = &cb;
        VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo dy = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        dy.dynamicStateCount = 2;
        dy.pDynamicStates = dyn;
        VkGraphicsPipelineCreateInfo gi = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        gi.stageCount = 2;
        gi.pStages = st;
        gi.pVertexInputState = &vin;
        gi.pInputAssemblyState = &ia;
        gi.pViewportState = &vp;
        gi.pRasterizationState = &rs;
        gi.pMultisampleState = &ms;
        gi.pDepthStencilState = &ds;
        gi.pColorBlendState = &bl;
        gi.pDynamicState = &dy;
        gi.layout = layout_ao;
        gi.renderPass = i == 0 ? rp_ao : rp_blur;
        if (vkCreateGraphicsPipelines(dev, cache, 1, &gi, nullptr, i == 0 ? &ao_pipe : &blur_pipe) != VK_SUCCESS) {
            log("vulkan: the ambient occlusion's pipelines not made");
            return false;
        }
    }

    // Samplers: linear (clamped), the shadow map's comparison, the waves'.
    VkSamplerCreateInfo si = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter = si.minFilter = VK_FILTER_LINEAR;
    si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    si.maxLod = VK_LOD_CLAMP_NONE;
    vkCreateSampler(dev, &si, nullptr, &linear);
    VkSamplerCreateInfo sc = si;
    sc.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    sc.compareEnable = VK_TRUE;
    sc.compareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
    vkCreateSampler(dev, &sc, nullptr, &cmp);
    VkSamplerCreateInfo sw = si;
    sw.addressModeU = sw.addressModeV = sw.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    if (vi.features.samplerAnisotropy) {
        sw.anisotropyEnable = VK_TRUE;
        sw.maxAnisotropy = std::min(8.0f, vi.props.limits.maxSamplerAnisotropy);
    }
    vkCreateSampler(dev, &sw, nullptr, &wsamp);

    begin();
    // A white texel (a stage without a texture), zeros (inputs a vertex
    // hasn't), the waves, the shadow map (1 by 1 without our shadows).
    white = image(1, 1, 1, VK_FORMAT_B8G8R8A8_UNORM, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
    if (!white) {
        return false;
    }
    uint32_t px = 0xFFFFFFFF;
    upload(white, {reinterpret_cast<const uint8_t *>(&px)}, {4u}, {0u});
    zeros = buffer(64, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (!zeros || !zeros->mem.map) {
        return false;
    }
    std::memset(zeros->mem.map, 0, 64);
    std::vector<std::vector<uint8_t>> lv = waves_levels();
    waves = image(WAVES, WAVES, static_cast<UINT>(lv.size()), VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                  VK_IMAGE_ASPECT_COLOR_BIT);
    if (!waves) {
        return false;
    }
    std::vector<const uint8_t *> wd;
    std::vector<UINT> wb, wr;
    for (auto &l : lv) {
        wd.push_back(l.data());
        wb.push_back(static_cast<UINT>(l.size()));
        wr.push_back(0);
    }
    upload(waves, wd, wb, wr);
    UINT side = shadows_on ? SHADOW : 1;
    smap = image(side, side, 1, VK_FORMAT_D32_SFLOAT,
                 VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_ASPECT_DEPTH_BIT);
    if (!smap || !framebuffer(smap, rp_depth, {smap->view})) {
        return false;
    }
    barrier(smap->image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkClearDepthStencilValue one = {1.0f, 0};
    VkImageSubresourceRange dr = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
    vkCmdClearDepthStencilImage(cmd(), smap->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &one, 1, &dr);
    barrier(smap->image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    return targets(d->width, d->height);
}

void Vk::free_all() {
    if (!dev) {
        return;
    }
    vkDeviceWaitIdle(dev);
    for (Slot &s : slots) {
        std::vector<IUnknown *> keep;
        keep.swap(s.keep);
        for (IUnknown *k : keep) {
            k->Release();
        }
    }
    for (Obj **o : {&back, &zbuf, &scene, &dhalf, &ao, &ao_blur, &smap, &white, &waves, &zeros}) {
        if (*o) {
            (*o)->Release();
            *o = nullptr;
        }
    }
    for (Slot &s : slots) {
        std::vector<Obj *> trash;
        trash.swap(s.trash);
        for (Obj *o : trash) {
            free_obj(o);
        }
    }
}

void Vk::destroy() {
    free_all();
    dead = true;
    if (dev) {
        chain_free();
        for (Slot &s : slots) {
            for (VkDescriptorPool p : s.pools) {
                vkDestroyDescriptorPool(dev, p, nullptr);
            }
            for (Ring *r : {&s.ring, &s.uniforms}) {
                for (Chunk &c : r->chunks) {
                    vkDestroyBuffer(dev, c.buf, nullptr);
                    heap.release(c.mem);
                }
            }
            if (s.sbuf) {
                vkDestroyBuffer(dev, s.sbuf, nullptr);
            }
            heap.release(s.smem);
            if (s.fence) {
                vkDestroyFence(dev, s.fence, nullptr);
            }
            if (s.acquired) {
                vkDestroySemaphore(dev, s.acquired, nullptr);
            }
        }
        for (auto &p : pipes) {
            if (p.second) {
                vkDestroyPipeline(dev, p.second, nullptr);
            }
        }
        for (auto &s : samplers) {
            vkDestroySampler(dev, s.second, nullptr);
        }
        for (VkSampler s : {linear, cmp, wsamp}) {
            if (s) {
                vkDestroySampler(dev, s, nullptr);
            }
        }
        for (VkPipeline p : {ao_pipe, blur_pipe}) {
            if (p) {
                vkDestroyPipeline(dev, p, nullptr);
            }
        }
        for (VkShaderModule m : mods) {
            if (m) {
                vkDestroyShaderModule(dev, m, nullptr);
            }
        }
        for (VkPipelineLayout l : {layout, layout_ao}) {
            if (l) {
                vkDestroyPipelineLayout(dev, l, nullptr);
            }
        }
        for (VkDescriptorSetLayout l : {set0, set1, set_ao}) {
            if (l) {
                vkDestroyDescriptorSetLayout(dev, l, nullptr);
            }
        }
        for (VkRenderPass rp : {rp_main, rp_depth, rp_ao, rp_blur}) {
            if (rp) {
                vkDestroyRenderPass(dev, rp, nullptr);
            }
        }
        if (cache) {
            vkDestroyPipelineCache(dev, cache, nullptr);
        }
        if (cmd_pool) {
            vkDestroyCommandPool(dev, cmd_pool, nullptr);
        }
    }
    if (surface) {
        vkDestroySurfaceKHR(vi.instance, surface, nullptr);
        surface = VK_NULL_HANDLE;
    }
    // The device itself when the last of its objects is given back.
    unref();
}

} // namespace

bool vulkan_ready(char *name, size_t size) {
    if (!start_instance()) {
        return false;
    }
    if (name && size) {
        std::strncpy(name, vi.props.deviceName, size - 1);
        name[size - 1] = 0;
    }
    return true;
}

Backend *vulkan_backend(Device *d) {
    if (!start_instance()) {
        return nullptr;
    }
    Vk *v = new Vk(d);
    if (!v->start()) {
        log("vulkan: the device not made");
        v->destroy();
        return nullptr;
    }
    return v;
}

} // namespace d11
} // namespace ujapi
