add_library(phalanx STATIC version.cpp instance.cpp diagnostics.cpp context.cpp boundary.cpp)
add_library(phalanx::phalanx ALIAS phalanx)

target_include_directories(phalanx PUBLIC
  $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>)
target_compile_features(phalanx PUBLIC cxx_std_20)
target_compile_definitions(phalanx PRIVATE PHALANX_VERSION="${PROJECT_VERSION}")
find_package(Threads REQUIRED)
target_link_libraries(phalanx PUBLIC Threads::Threads PRIVATE phalanx_warnings)
