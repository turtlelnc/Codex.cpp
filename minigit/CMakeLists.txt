cmake_minimum_required(VERSION 3.18)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  project(MiniGit LANGUAGES CXX)
  enable_testing()
endif()

add_library(codex-minigit STATIC repository.cpp)
target_compile_features(codex-minigit PUBLIC cxx_std_17)
target_include_directories(codex-minigit PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
set_target_properties(codex-minigit PROPERTIES CXX_EXTENSIONS OFF)

add_executable(minigit-metadata-test metadata_test.cpp)
target_link_libraries(minigit-metadata-test PRIVATE codex-minigit)
set_target_properties(minigit-metadata-test PROPERTIES CXX_EXTENSIONS OFF)
add_test(NAME minigit-metadata COMMAND minigit-metadata-test)
find_package(Git 2.29 QUIET)
if(Git_FOUND)
  add_test(NAME minigit-git-interop COMMAND "${CMAKE_COMMAND}"
    "-DGIT=${GIT_EXECUTABLE}" "-DPROBE=$<TARGET_FILE:minigit-metadata-test>"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/git_interop_test.cmake")
endif()
