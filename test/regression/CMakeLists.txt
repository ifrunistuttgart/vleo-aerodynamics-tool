find_package(GTest)
find_package(spdlog)

add_executable(gpu_golden_test test_gpu_golden.cpp)

target_include_directories(
    gpu_golden_test
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../loads
)
target_compile_definitions(
    gpu_golden_test
    PRIVATE
        VAT_GOLDEN_FILE="${CMAKE_CURRENT_SOURCE_DIR}/golden/gpu_golden.txt"
        VAT_TEST_GEOMETRY_DIR="${CMAKE_CURRENT_SOURCE_DIR}/.."
)
target_link_libraries(
    gpu_golden_test
    PRIVATE
        GTest::gtest_main
        spdlog::spdlog
        loads
        core
        gsi_models
        shading
        geometry
        Vat::projected_area
)

include(GoogleTest)
gtest_discover_tests(gpu_golden_test PROPERTIES LABELS golden)
