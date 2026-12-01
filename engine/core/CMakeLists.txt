add_library(okaki_core STATIC src/version.cpp)
target_compile_definitions(okaki_core PUBLIC OKAKI_ENGINE_VERSION=\"${PROJECT_VERSION}\")
target_include_directories(okaki_core PUBLIC include)
target_compile_features(okaki_core PUBLIC cxx_std_20)

add_executable(version_test tests/version_test.cpp)
target_link_libraries(version_test PRIVATE okaki_core)
add_test(NAME version_test COMMAND version_test)
