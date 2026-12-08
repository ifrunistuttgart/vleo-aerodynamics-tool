#include "backend.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdlib>
#include <stdexcept>

namespace vat::gpu {

namespace {

constexpr int k_unset = -1;
std::atomic<int> g_default_backend{k_unset};

} // namespace

void set_default_backend(Backend backend) { g_default_backend.store(static_cast<int>(backend)); }

void clear_default_backend() { g_default_backend.store(k_unset); }

std::optional<Backend> parse_backend(std::string_view name) {
    std::string lower(name);
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (lower == "opengl") {
        return Backend::OpenGL;
    }
    if (lower == "vulkan") {
        return Backend::Vulkan;
    }
    return std::nullopt;
}

std::string to_string(Backend backend) {
    switch (backend) {
    case Backend::OpenGL:
        return "opengl";
    case Backend::Vulkan:
        return "vulkan";
    }
    throw std::invalid_argument("to_string: invalid Backend value");
}

Backend default_backend() {
    const int set = g_default_backend.load();
    if (set != k_unset) {
        return static_cast<Backend>(set);
    }
    const char* env = std::getenv("VAT_GPU_BACKEND");
    if (env == nullptr || *env == '\0') {
        return Backend::OpenGL;
    }
    const std::optional<Backend> parsed = parse_backend(env);
    if (!parsed) {
        throw std::invalid_argument(std::string("VAT_GPU_BACKEND must be 'opengl' or 'vulkan', got '") + env + "'");
    }
    return *parsed;
}

} // namespace vat::gpu
