cmake_minimum_required(VERSION 3.20)

option(OGCCDB_RUNTIME_BUILD_TESTS "Build the tests" ON)
# A self-contained shared library with only the C API, for programs that load the
# runtime at run time (engine plugins). ogccdb-core must be built with
# -DCMAKE_POSITION_INDEPENDENT_CODE=ON to be linked into it.
option(OGCCDB_RUNTIME_BUILD_SHARED_C "Build the shared C library ogccdb_runtime_c" OFF)
if(OGCCDB_RUNTIME_BUILD_TESTS)
  list(APPEND VCPKG_MANIFEST_FEATURES tests)
endif()

project(ogccdb-runtimepublisher VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release)
endif()

include(GNUInstallDirs)

# While ogccdb-core is 0.x, a minor release may change its API: 0.4 accepts 0.4.z only.
find_package(ogccdb-core 0.4 CONFIG REQUIRED)
find_package(Threads REQUIRED)

add_library(ogccdb_runtime
  src/math.cpp
  src/geodesy.cpp
  src/tile_tree.cpp
  src/terrain_mesh.cpp
  src/selection.cpp
  src/terrain.cpp
  src/c_api.cpp
)
add_library(ogccdb::runtime ALIAS ogccdb_runtime)
set_target_properties(ogccdb_runtime PROPERTIES EXPORT_NAME runtime POSITION_INDEPENDENT_CODE ON)
target_include_directories(ogccdb_runtime PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)
# GDAL (found by ogccdb-core's package) only for its configuration options in the C API.
target_link_libraries(ogccdb_runtime PUBLIC ogccdb::core Threads::Threads PRIVATE GDAL::GDAL)
target_compile_options(ogccdb_runtime PRIVATE
  $<$<CXX_COMPILER_ID:GNU,Clang>:-Wall -Wextra -Wpedantic>
  $<$<CXX_COMPILER_ID:MSVC>:/W4>
)

if(OGCCDB_RUNTIME_BUILD_SHARED_C)
  # c_api.cpp is compiled again here so that its functions get exported; the rest
  # comes from the static library. Everything but ogccdb_rt_* stays hidden,
  # including the C++ standard library and ogccdb-core, so the library can share
  # a process with code built against another C++ standard library.
  add_library(ogccdb_runtime_c SHARED src/c_api.cpp)
  add_library(ogccdb::runtime_c ALIAS ogccdb_runtime_c)
  set_target_properties(ogccdb_runtime_c PROPERTIES
    EXPORT_NAME runtime_c
    C_VISIBILITY_PRESET hidden
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
  )
  target_compile_definitions(ogccdb_runtime_c PRIVATE OGCCDB_RT_BUILDING_SHARED)
  target_include_directories(ogccdb_runtime_c PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
  )
  target_link_libraries(ogccdb_runtime_c PRIVATE ogccdb_runtime GDAL::GDAL)
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_options(ogccdb_runtime_c PRIVATE
      "LINKER:--version-script=${CMAKE_CURRENT_SOURCE_DIR}/src/ogccdb_runtime_c.map"
      "LINKER:--exclude-libs,ALL"
      "LINKER:--no-undefined"
    )
    set_property(TARGET ogccdb_runtime_c APPEND PROPERTY LINK_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/ogccdb_runtime_c.map)
  endif()
  install(TARGETS ogccdb_runtime_c
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
  )
endif()

# Install the library, headers and a CMake package:
# find_package(ogccdb-runtimepublisher) gives ogccdb::runtime.
include(CMakePackageConfigHelpers)
set(OGCCDB_RUNTIME_CMAKE_DIR ${CMAKE_INSTALL_LIBDIR}/cmake/ogccdb-runtimepublisher)
install(TARGETS ogccdb_runtime EXPORT ogccdb-runtimepublisher-targets
  ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
  LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
  RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT ogccdb-runtimepublisher-targets NAMESPACE ogccdb:: DESTINATION ${OGCCDB_RUNTIME_CMAKE_DIR})
configure_package_config_file(cmake/ogccdb-runtimepublisher-config.cmake.in
  ${CMAKE_CURRENT_BINARY_DIR}/ogccdb-runtimepublisher-config.cmake
  INSTALL_DESTINATION ${OGCCDB_RUNTIME_CMAKE_DIR}
)
write_basic_package_version_file(
  ${CMAKE_CURRENT_BINARY_DIR}/ogccdb-runtimepublisher-config-version.cmake
  COMPATIBILITY SameMinorVersion
)
install(FILES
  ${CMAKE_CURRENT_BINARY_DIR}/ogccdb-runtimepublisher-config.cmake
  ${CMAKE_CURRENT_BINARY_DIR}/ogccdb-runtimepublisher-config-version.cmake
  DESTINATION ${OGCCDB_RUNTIME_CMAKE_DIR}
)

if(OGCCDB_RUNTIME_BUILD_TESTS)
  enable_testing()
  find_package(GTest REQUIRED)
  add_executable(ogccdb_runtime_tests
    tests/test_geodesy.cpp
    tests/test_tile_tree.cpp
    tests/test_terrain_mesh.cpp
    tests/test_selection.cpp
    tests/test_terrain.cpp
    tests/test_c_api.c
    tests/test_c_api.cpp
  )
  target_link_libraries(ogccdb_runtime_tests PRIVATE ogccdb::runtime GDAL::GDAL GTest::gtest_main)
  target_compile_options(ogccdb_runtime_tests PRIVATE
    $<$<COMPILE_LANG_AND_ID:CXX,GNU,Clang>:-Wall -Wextra -Wpedantic>
  )
  gtest_discover_tests(ogccdb_runtime_tests)

  # Pure helpers of the engine plugin (no engine headers needed).
  add_executable(ogccdb_runtime_plugin_tests tests/test_plugin_helpers.cpp)
  target_include_directories(ogccdb_runtime_plugin_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/plugins/OgcCdbTerrain/Source/OgcCdbTerrain/Private)
  target_link_libraries(ogccdb_runtime_plugin_tests PRIVATE ogccdb::runtime GTest::gtest_main)
  gtest_discover_tests(ogccdb_runtime_plugin_tests)

  if(OGCCDB_RUNTIME_BUILD_SHARED_C AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
    # Loads the shared library the way the engine plugin does (dlopen, local
    # and deep binding) and streams a store through it.
    add_executable(ogccdb_runtime_shared_tests tests/test_shared_library.cpp)
    target_compile_definitions(ogccdb_runtime_shared_tests PRIVATE
      OGCCDB_RT_SHARED_LIBRARY="$<TARGET_FILE:ogccdb_runtime_c>")
    target_link_libraries(ogccdb_runtime_shared_tests PRIVATE ogccdb::core GTest::gtest_main ${CMAKE_DL_LIBS})
    target_include_directories(ogccdb_runtime_shared_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include
      ${CMAKE_CURRENT_SOURCE_DIR}/plugins/OgcCdbTerrain/Source/OgcCdbTerrain/Private)
    add_dependencies(ogccdb_runtime_shared_tests ogccdb_runtime_c)
    gtest_discover_tests(ogccdb_runtime_shared_tests)
  endif()
endif()
