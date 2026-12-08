#pragma once
#include <optional>
#include <string>
#include <string_view>

#include "device.h"

namespace vat::gpu {

/**
 * @brief Sets the backend that devices created afterwards use; thread safe.
 *
 * Does not check that the backend is built in: this target does not know. create_device() checks
 * availability (see available_backends()) and throws if the backend is missing.
 *
 * @param backend The backend; overrides the VAT_GPU_BACKEND environment variable.
 */
void set_default_backend(Backend backend);

/**
 * @brief Forgets set_default_backend(), so the environment variable decides again.
 */
void clear_default_backend();

/**
 * @brief The backend devices use unless one is requested explicitly.
 *
 * The value of set_default_backend() if there is one, else the environment variable
 * VAT_GPU_BACKEND (`opengl` or `vulkan`, case-insensitive, read on every call), else OpenGL.
 *
 * @return The default backend.
 * @throws std::invalid_argument if VAT_GPU_BACKEND holds anything else.
 */
Backend default_backend();

/**
 * @brief Parses a backend name.
 * @param name `opengl` or `vulkan`, case-insensitive.
 * @return The backend, or nothing for any other text.
 */
std::optional<Backend> parse_backend(std::string_view name);

/** @brief Lower-case name of a backend. */
std::string to_string(Backend backend);

} // namespace vat::gpu
