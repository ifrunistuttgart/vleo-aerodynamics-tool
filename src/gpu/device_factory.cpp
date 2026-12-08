#include "device_factory.h"

#include <stdexcept>
#include <string>

#if VAT_ENABLE_OPENGL
#include "gl_device.h"
#endif

namespace vat::gpu {

std::vector<Backend> available_backends() {
    std::vector<Backend> backends;
#if VAT_ENABLE_OPENGL
    backends.push_back(Backend::OpenGL);
#endif
#if VAT_ENABLE_VULKAN
    backends.push_back(Backend::Vulkan);
#endif
    return backends;
}

std::unique_ptr<IDevice> create_device(std::optional<Backend> backend) {
    const Backend chosen = backend.value_or(default_backend());
    switch (chosen) {
    case Backend::OpenGL:
#if VAT_ENABLE_OPENGL
        return std::make_unique<gl::GlDevice>();
#else
        break;
#endif
    case Backend::Vulkan:
#if VAT_ENABLE_VULKAN
        throw std::runtime_error("The Vulkan backend is not implemented yet");
#else
        break;
#endif
    }
    throw std::runtime_error("GPU backend '" + to_string(chosen) +
                             "' is not available in this build (see CMake options VAT_ENABLE_OPENGL and "
                             "VAT_ENABLE_VULKAN)");
}

} // namespace vat::gpu
