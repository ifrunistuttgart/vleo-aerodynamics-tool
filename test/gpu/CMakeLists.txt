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
        Vat::gl
        Vat::loads
        Vat::shading
        Vat::gsi_models
        Vat::projected_area
        Vat::core
)

include(GoogleTest)
gtest_discover_tests(shader_compile_test)
