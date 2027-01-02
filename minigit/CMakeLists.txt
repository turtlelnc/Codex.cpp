cmake_minimum_required(VERSION 3.18)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  project(MiniGit LANGUAGES CXX)
  enable_testing()
endif()

if(NOT WIN32)
  find_package(OpenSSL REQUIRED COMPONENTS Crypto)
endif()
find_package(ZLIB REQUIRED)

add_library(codex-minigit STATIC repository.cpp digest.cpp index.cpp object.cpp pack.cpp tree.cpp log.cpp status.cpp diff.cpp untracked.cpp write.cpp merge.cpp hosted.cpp)
target_link_libraries(codex-minigit PRIVATE ZLIB::ZLIB)
if(WIN32)
  target_link_libraries(codex-minigit PRIVATE bcrypt)
else()
  target_link_libraries(codex-minigit PRIVATE OpenSSL::Crypto)
endif()
target_compile_features(codex-minigit PUBLIC cxx_std_17)
target_include_directories(codex-minigit PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
set_target_properties(codex-minigit PROPERTIES CXX_EXTENSIONS OFF)

add_executable(minigit-metadata-test metadata_test.cpp)
target_link_libraries(minigit-metadata-test PRIVATE codex-minigit)
set_target_properties(minigit-metadata-test PROPERTIES CXX_EXTENSIONS OFF)
add_test(NAME minigit-metadata COMMAND minigit-metadata-test)
add_executable(minigit-index-test index_test.cpp)
target_link_libraries(minigit-index-test PRIVATE codex-minigit)
add_test(NAME minigit-index COMMAND minigit-index-test)
find_package(Git 2.29 QUIET)
if(Git_FOUND)
  add_test(NAME minigit-git-interop COMMAND "${CMAKE_COMMAND}"
    "-DGIT=${GIT_EXECUTABLE}" "-DPROBE=$<TARGET_FILE:minigit-metadata-test>"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/git_interop_test.cmake")
  add_test(NAME minigit-git-index-interop COMMAND "${CMAKE_COMMAND}"
    "-DGIT=${GIT_EXECUTABLE}" "-DPROBE=$<TARGET_FILE:minigit-index-test>"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/git_index_interop_test.cmake")
endif()

add_executable(minigit main.cpp)
option(MINIGIT_HTTP "Build standalone Git smart HTTP commands" OFF)
if(MINIGIT_HTTP)
  find_package(CURL 7.85 REQUIRED)
  target_sources(minigit PRIVATE remote.cpp transfer_pack.cpp)
  if(UNIX OR WIN32)
    target_sources(minigit PRIVATE ssh.cpp)
    target_compile_definitions(minigit PRIVATE MINIGIT_SSH=1)
  endif()
  target_compile_definitions(minigit PRIVATE MINIGIT_HTTP=1)
  target_link_libraries(minigit PRIVATE CURL::libcurl)
endif()
target_link_libraries(minigit PRIVATE codex-minigit)
add_executable(minigit-tree-test tree_test.cpp)
target_link_libraries(minigit-tree-test PRIVATE codex-minigit ZLIB::ZLIB)
add_test(NAME minigit-tree COMMAND minigit-tree-test)
find_package(Python3 QUIET COMPONENTS Interpreter)
if(Git_FOUND AND Python3_Interpreter_FOUND)
  if(MINIGIT_HTTP)
    if(UNIX)
      add_test(NAME minigit-ssh COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/ssh_interop.py" "$<TARGET_FILE:minigit>")
    endif()
    add_test(NAME minigit-smart-http COMMAND "${Python3_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/remote_interop.py" "$<TARGET_FILE:minigit>")
  endif()
  add_test(NAME minigit-merge-interop COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/merge_interop.py" "$<TARGET_FILE:minigit>")
  add_test(NAME minigit-write-interop COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/write_interop.py" "$<TARGET_FILE:minigit>")
  add_test(NAME minigit-cli-interop COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/cli_interop.py" "$<TARGET_FILE:minigit>")
endif()
