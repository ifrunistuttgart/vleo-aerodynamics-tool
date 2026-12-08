find_package(GTest)
find_package(OpenGL REQUIRED)
find_package(glfw3 REQUIRED CONFIG)
find_package(GLEW REQUIRED)
find_package(glm REQUIRED CONFIG)
find_package(spdlog REQUIRED CONFIG)

add_executable(
    shading_pipeline_test
    unit_test_pipeline.cpp
    test_binary_shader.cpp
    test_cop_shader.cpp
    test_viewport.cpp
    test_pixel_sizing.cpp
    integration_test_pipeline.cpp
)

target_include_directories(
    shading_pipeline_test
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/..
)

target_link_libraries(
    shading_pipeline_test
    PRIVATE
        GTest::gtest_main
        spdlog::spdlog
        OpenGL::GL
        glfw
        GLEW::GLEW
        Vat::gl
        glm::glm
        shading
        core
        geometry
)

include(GoogleTest)
gtest_discover_tests(shading_pipeline_test)

add_subdirectory(geometries)
