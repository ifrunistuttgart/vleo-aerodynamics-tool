#pragma once
#include <memory>
#include <optional>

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

} // namespace vat::gpu
