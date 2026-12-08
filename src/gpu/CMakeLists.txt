find_package(glm REQUIRED CONFIG)
find_package(spdlog REQUIRED CONFIG)

# Backend-neutral part: interfaces, backend selection, shader templating, flow camera.
# No graphics API header may appear here.
add_library(
    gpu
    backend.cpp
    backend.h
    device.h
    flow_camera.cpp
    flow_camera.h
    shader_source.cpp
    shader_source.h
)

target_compile_features(gpu PRIVATE cxx_std_20)
target_include_directories(
    gpu
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
        $<INSTALL_INTERFACE:include>
)
target_link_libraries(gpu PUBLIC glm::glm)
target_link_libraries(gpu PRIVATE spdlog::spdlog)

add_library(Vat::gpu ALIAS gpu)

# The one place that knows which backends were built: create_device() and available_backends().
add_library(gpu_runtime device_factory.cpp device_factory.h)

target_compile_features(gpu_runtime PRIVATE cxx_std_20)
target_compile_definitions(
    gpu_runtime
    PRIVATE
        VAT_ENABLE_OPENGL=$<BOOL:${VAT_ENABLE_OPENGL}>
        VAT_ENABLE_VULKAN=$<BOOL:${VAT_ENABLE_VULKAN}>
)
target_include_directories(
    gpu_runtime
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
        $<INSTALL_INTERFACE:include>
)
target_link_libraries(gpu_runtime PUBLIC Vat::gpu)
if(VAT_ENABLE_OPENGL)
    target_link_libraries(gpu_runtime PRIVATE Vat::gl)
endif()

add_library(Vat::gpu_runtime ALIAS gpu_runtime)
