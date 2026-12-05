#include "../d3d11/frame.h"

namespace ujapi {
namespace d11 {

Backend *vulkan_backend(Device *) {
    return nullptr;
}

} // namespace d11
} // namespace ujapi
