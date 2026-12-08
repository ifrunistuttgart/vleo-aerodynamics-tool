#include "device_factory.h"

#include <stdexcept>
#include <string>

#if VAT_ENABLE_OPENGL
#include "gl_device.h"
#endif

#if VAT_ENABLE_VULKAN
#error "VAT_ENABLE_VULKAN needs a Vulkan entry in backend_table() (GRAPHICS_BACKEND_PLAN.md step 2)"
#endif

namespace vat::gpu {

namespace {

struct BackendEntry {
    Backend backend;
    std::unique_ptr<IDevice> (*create)();
};

// The single list of backends that exist in this build; available_backends() and create_device() both read it.
std::vector<BackendEntry> backend_table() {
    std::vector<BackendEntry> table;
#if VAT_ENABLE_OPENGL
    table.push_back({Backend::OpenGL, [] { return std::unique_ptr<IDevice>(std::make_unique<gl::GlDevice>()); }});
#endif
    return table;
}

} // namespace

std::vector<Backend> available_backends() {
    std::vector<Backend> backends;
    for (const BackendEntry& entry : backend_table()) {
        backends.push_back(entry.backend);
    }
    return backends;
}

std::unique_ptr<IDevice> create_device(std::optional<Backend> backend) {
    const Backend chosen = backend.value_or(default_backend());
    for (const BackendEntry& entry : backend_table()) {
        if (entry.backend == chosen) {
            return entry.create();
        }
    }
    std::string names;
    for (const Backend available : available_backends()) {
        names += (names.empty() ? "" : ", ") + to_string(available);
    }
    throw std::runtime_error("GPU backend '" + to_string(chosen) +
                             "' is not available in this build (available: " + (names.empty() ? "none" : names) + ")");
}

} // namespace vat::gpu
