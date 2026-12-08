find_package(GTest)
find_package(glm REQUIRED CONFIG)

# The conda shaderc package ships no CMake config, only the header and the import library.
find_path(SHADERC_INCLUDE_DIR shaderc/shaderc.hpp REQUIRED)
find_library(SHADERC_LIBRARY NAMES shaderc_shared shaderc REQUIRED)

# Compiles every shader the project has, as GLSL for OpenGL and for Vulkan; no GPU needed.
add_executable(shader_compile_test test_shader_compile.cpp)
target_include_directories(shader_compile_test PRIVATE ${SHADERC_INCLUDE_DIR})
target_link_libraries(
    shader_compile_test
    PRIVATE
        GTest::gtest_main
        glm::glm
        ${SHADERC_LIBRARY}
        Vat::loads
        Vat::shading
        Vat::gsi_models
        Vat::projected_area
        Vat::core
)

# The device layer through gpu::create_device(), once per available backend.
add_executable(gpu_device_test test_device.cpp)
target_link_libraries(
    gpu_device_test
    PRIVATE GTest::gtest_main glm::glm Vat::gpu Vat::gpu_runtime
)

if(VAT_ENABLE_OPENGL)
    # Context-scoping tests of the OpenGL backend query the current GLFW context.
    target_link_libraries(gpu_device_test PRIVATE Vat::gl)
    target_compile_definitions(gpu_device_test PRIVATE VAT_TEST_OPENGL=1)
    target_link_libraries(shader_compile_test PRIVATE Vat::gl)
    target_compile_definitions(shader_compile_test PRIVATE VAT_TEST_OPENGL=1)
endif()

include(GoogleTest)
gtest_discover_tests(shader_compile_test)
gtest_discover_tests(gpu_device_test)
