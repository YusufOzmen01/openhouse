cmake_minimum_required(VERSION 3.22.1)
project(openhouse_android LANGUAGES CXX C)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Optimize tracking, Ceres Solver, and Eigen with maximum performance
add_compile_options(-O3 -DNDEBUG)
add_compile_definitions(NDEBUG)

# The openhouse repository root (this file is apps/openhouse-android/openhouse/CMakeLists.txt).
set(OPENHOUSE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../..")

include(FetchContent)

# 1. Eigen3 (header-only, imported interface target)
if(NOT TARGET Eigen3::Eigen)
  FetchContent_Declare(
    eigen
    URL https://gitlab.com/libeigen/eigen/-/archive/3.4.0/eigen-3.4.0.tar.gz
  )
  FetchContent_GetProperties(eigen)
  if(NOT eigen_POPULATED)
    FetchContent_Populate(eigen)
    set(Eigen3_VERSION "3.4.0" CACHE STRING "" FORCE)
    set(EIGEN3_VERSION "3.4.0" CACHE STRING "" FORCE)
    set(EIGEN3_INCLUDE_DIR "${eigen_SOURCE_DIR}" CACHE PATH "" FORCE)
    set(Eigen3_DIR "${eigen_SOURCE_DIR}" CACHE PATH "" FORCE)
    list(APPEND CMAKE_MODULE_PATH "${eigen_SOURCE_DIR}/cmake")
    list(APPEND CMAKE_PREFIX_PATH "${eigen_SOURCE_DIR}/cmake" "${eigen_SOURCE_DIR}")
    add_library(eigen_headers INTERFACE IMPORTED)
    target_include_directories(eigen_headers INTERFACE "${eigen_SOURCE_DIR}")
    add_library(Eigen3::Eigen ALIAS eigen_headers)
  endif()
endif()

# 2. nlohmann_json (header-only, imported interface target)
if(NOT TARGET nlohmann_json::nlohmann_json)
  FetchContent_Declare(
    nlohmann_json
    URL https://github.com/nlohmann/json/archive/refs/tags/v3.11.3.tar.gz
  )
  FetchContent_GetProperties(nlohmann_json)
  if(NOT nlohmann_json_POPULATED)
    FetchContent_Populate(nlohmann_json)
    add_library(nlohmann_headers INTERFACE IMPORTED)
    target_include_directories(nlohmann_headers INTERFACE "${nlohmann_json_SOURCE_DIR}/include")
    add_library(nlohmann_json::nlohmann_json ALIAS nlohmann_headers)
  endif()
endif()

# 3. Ceres Solver (builds miniglog for Android)
if(NOT TARGET Ceres::ceres)
  FetchContent_Declare(
    ceres
    URL https://github.com/ceres-solver/ceres-solver/archive/refs/tags/2.2.0.tar.gz
  )
  set(MINIGLOG ON CACHE BOOL "" FORCE)
  set(SUITESPARSE OFF CACHE BOOL "" FORCE)
  set(EIGENSPARSE OFF CACHE BOOL "" FORCE)
  set(LAPACK OFF CACHE BOOL "" FORCE)
  set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
  set(BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
  set(BUILD_BENCHMARKS OFF CACHE BOOL "" FORCE)
  set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
  FetchContent_MakeAvailable(ceres)
  if(TARGET ceres AND NOT TARGET Ceres::ceres)
    add_library(Ceres::ceres ALIAS ceres)
  endif()
endif()

# OpenHouse configuration for Android
set(LH_BUILD_USB ON CACHE BOOL "" FORCE)
set(LH_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
set(LH_BUILD_VIEWER OFF CACHE BOOL "" FORCE)
set(LH_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(LH_BUILD_OPENVR_DRIVER OFF CACHE BOOL "" FORCE)

add_subdirectory(${OPENHOUSE_ROOT} openhouse_core EXCLUDE_FROM_ALL)

# JNI wrapper library. liblh's code is built into it (as lhtool does), so the session and the
# JNI share the one copy of lh_hidapi and its registered USB devices.
add_library(openhouse_jni SHARED
  src/main/cpp/lighthouse_jni.cpp
  $<TARGET_OBJECTS:lh_runtime>
)

target_include_directories(openhouse_jni PRIVATE
  ${OPENHOUSE_ROOT}/include
  ${OPENHOUSE_ROOT}/src
)

target_link_libraries(openhouse_jni PRIVATE
  lh_usb
  lh_tracking
  Ceres::ceres
  Eigen3::Eigen
  nlohmann_json::nlohmann_json
  log
)
