# Discover the gtest cases when ctest runs, not after each build. CMake 4.4's POST_BUILD
# discovery names its JSON scratch file after an empty target name, so two test executables
# in one directory that Ninja links in parallel overwrite each other's test list (one suite
# gets registered twice, the other not at all). PRE_TEST discovery runs serially in ctest.
set(CMAKE_GTEST_DISCOVER_TESTS_DISCOVERY_MODE PRE_TEST)

if(VAT_ENABLE_OPENGL)
    add_subdirectory(gl)
endif()
add_subdirectory(gpu)
add_subdirectory(loads)
add_subdirectory(gsi_models)
add_subdirectory(projected_area)
add_subdirectory(geometry)
add_subdirectory(shading)
add_subdirectory(remeshing)
add_subdirectory(regression)
