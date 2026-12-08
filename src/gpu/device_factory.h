#pragma once
#include <memory>
#include <optional>
#include <vector>

#include "backend.h"
#include "device.h"

namespace vat::gpu {

/**
 * @brief Creates a device; every caller gets its own, so no two share a context or queue.
 *
 * @param backend The backend; default_backend() if omitted.
 * @return The new device.
 * @throws std::runtime_error if the backend was not compiled in or cannot be initialised.
 */
std::unique_ptr<IDevice> create_device(std::optional<Backend> backend = std::nullopt);

/**
 * @brief Backends compiled in (CMake options VAT_ENABLE_OPENGL and VAT_ENABLE_VULKAN).
 *
 * Exactly the backends create_device() can construct; both read the same table.
 *
 * Defined in the gpu_runtime target, which knows what was built.
 */
std::vector<Backend> available_backends();

} // namespace vat::gpu
