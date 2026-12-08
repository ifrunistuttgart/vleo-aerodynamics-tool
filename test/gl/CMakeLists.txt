find_package(GTest)
find_package(glm REQUIRED CONFIG)

add_executable(gl_test test_texture_2d.cpp test_shader_source.cpp)

target_link_libraries(gl_test PRIVATE GTest::gtest_main glm::glm Vat::gl)

include(GoogleTest)
gtest_discover_tests(gl_test)
