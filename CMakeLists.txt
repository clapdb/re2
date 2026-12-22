# Copyright 2015 The RE2 Authors.  All Rights Reserved.
# Use of this source code is governed by a BSD-style
# license that can be found in the LICENSE file.

# https://github.com/google/oss-policies-info/blob/main/foundational-cxx-support-matrix.md
cmake_minimum_required(VERSION 3.22)

project(RE2 CXX)
include(CMakePackageConfigHelpers)
include(CTest)
include(GNUInstallDirs)

set(RE2_CXX_VERSION cxx_std_23)

option(RE2_SAFECPP "Harden RE2 core primitives with rutlang-ai/safecpp" OFF)
set(RE2_SAFECPP_DIR "" CACHE PATH "Optional local path to rutlang-ai/safecpp checkout")

if(RE2_SAFECPP)
  if(RE2_SAFECPP_DIR)
    set(_RE2_SAFECPP_INCLUDE_DIR "${RE2_SAFECPP_DIR}/include")
  else()
    include(FetchContent)
    FetchContent_Declare(
      safecpp
      GIT_REPOSITORY https://github.com/rutlang-ai/safecpp.git
      GIT_TAG be3746c77ef8bbf857ed1e51268f0dd2df93d622
      GIT_SHALLOW TRUE)
    set(SAFECPP_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(SAFECPP_BUILD_CLANG_PLUGIN OFF CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(safecpp)
    set(_RE2_SAFECPP_INCLUDE_DIR "${safecpp_SOURCE_DIR}/include")
  endif()
endif()

option(BUILD_SHARED_LIBS "build shared libraries" OFF)
option(RE2_USE_ICU "build against ICU for full Unicode properties support" OFF)

# For historical reasons, this is just "USEPCRE", not "RE2_USE_PCRE".
option(USEPCRE "build against PCRE for testing and benchmarking" OFF)

# See https://groups.google.com/g/re2-dev/c/P6_NM0YIWvA for details.
# This has no effect unless RE2 is being built for an Apple platform
# such as macOS or iOS.
option(RE2_BUILD_FRAMEWORK "build RE2 as a framework" OFF)

# CMake seems to have no way to enable/disable testing per subproject,
# so we provide an option similar to BUILD_TESTING, but just for RE2.
# RE2_BUILD_TESTING builds and runs tests, and builds benchmarks
# RE2_TEST and RE2_BENCHMARK provide more fine-grained control.
option(RE2_TEST "build and run RE2 tests" OFF)
option(RE2_BENCHMARK "build RE2 benchmarks" OFF)
option(RE2_BUILD_TESTING "build and run RE2 tests; build RE2 benchmarks" OFF)

# RE2_INSTALL (which defaults to ON) controls whether the installation
# rules are generated.
option(RE2_INSTALL "install RE2" ON)

# The pkg-config Requires: field.
set(REQUIRES)

# ABI version
# http://tldp.org/HOWTO/Program-Library-HOWTO/shared-libraries.html
set(SONAME 12)

set(EXTRA_TARGET_LINK_LIBRARIES)

if(MSVC)
  if(MSVC_VERSION LESS 1920)
    message(FATAL_ERROR "you need Visual Studio 2019 or later")
  endif()
  if(BUILD_SHARED_LIBS)
    set(CMAKE_WINDOWS_EXPORT_ALL_SYMBOLS ON)
  endif()
  # CMake defaults to /W3, but some users like /W4 (or /Wall) and /WX,
  # so we disable various warnings that aren't particularly helpful.
  add_compile_options(/wd4100 /wd4201 /wd4456 /wd4457 /wd4702 /wd4815)
  # Without a byte order mark (BOM), Visual Studio assumes that the source
  # file is encoded using the current user code page, so we specify UTF-8.
  add_compile_options(/utf-8)
endif()

if(WIN32)
  add_definitions(-DUNICODE -D_UNICODE -DSTRICT -DNOMINMAX)
  add_definitions(-D_CRT_SECURE_NO_WARNINGS -D_SCL_SECURE_NO_WARNINGS)
endif()

if(UNIX)
  set(THREADS_PREFER_PTHREAD_FLAG ON)
  find_package(Threads REQUIRED)
endif()

if(RE2_USE_ICU)
  if(NOT TARGET ICU::uc)
    find_package(ICU REQUIRED COMPONENTS uc)
  endif()
  add_definitions(-DRE2_USE_ICU)
  list(APPEND REQUIRES icu-uc)
endif()

if(USEPCRE)
  add_definitions(-DUSEPCRE)
  list(APPEND EXTRA_TARGET_LINK_LIBRARIES pcre)
endif()

list(JOIN REQUIRES " " REQUIRES)

set(RE2_SOURCES
    re2/runtime.cc
    re2/bitmap256.cc
    re2/bitstate.cc
    re2/compile.cc
    re2/dfa.cc
    re2/filtered_re2.cc
    re2/mimics_pcre.cc
    re2/nfa.cc
    re2/onepass.cc
    re2/parse.cc
    re2/perl_groups.cc
    re2/prefilter.cc
    re2/prefilter_tree.cc
    re2/prog.cc
    re2/re2.cc
    re2/regexp.cc
    re2/set.cc
    re2/simplify.cc
    re2/tostring.cc
    re2/unicode_casefold.cc
    re2/unicode_groups.cc
    util/rune.cc
    util/strutil.cc
    )

set(RE2_HEADERS
    re2/dfa.h
    re2/filtered_re2.h
    re2/re2.h
    re2/safecpp_re2.h
    re2/set.h
    re2/stringpiece.h
    re2/support.h
    )

add_library(re2 ${RE2_SOURCES})
target_compile_features(re2 PUBLIC ${RE2_CXX_VERSION})
# This fork uses POSIX synchronization and the Itanium allocation ABI.
if(NOT UNIX)
  message(FATAL_ERROR "The runtime-free RE2 port currently supports POSIX systems")
endif()
if(RE2_USE_ICU)
  message(FATAL_ERROR "ICU's C++ API introduces a C++ runtime dependency; use the built-in Unicode tables")
endif()
target_compile_options(re2 PRIVATE -fno-exceptions -fno-rtti)
# libstdc++ headers otherwise auto-enable out-of-line assertion helpers at -O0.
# RE2 and vendor assertions remain enabled in Debug builds.
target_compile_definitions(re2 PUBLIC _GLIBCXX_NO_ASSERTIONS)
function(re2_no_stdlib target)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    target_link_options(${target} PRIVATE -nostdlib++)
    target_link_libraries(${target} PRIVATE m)
  elseif(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    target_link_options(${target} PRIVATE -nodefaultlibs)
    target_link_libraries(${target} PRIVATE m c gcc_s gcc)
  else()
    message(FATAL_ERROR "Runtime-free linking requires GCC or Clang")
  endif()
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_options(${target} PRIVATE -Wl,--no-undefined -Wl,--as-needed)
  endif()
endfunction()
re2_no_stdlib(re2)
if(BUILD_SHARED_LIBS AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
  # Keep allocation/guard ABI entry points private to this shared object.
  target_link_options(re2 PRIVATE "LINKER:--version-script=${CMAKE_CURRENT_SOURCE_DIR}/libre2.symbols")
  set_property(TARGET re2 APPEND PROPERTY LINK_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/libre2.symbols")
endif()
target_include_directories(re2 PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>)
if(RE2_SAFECPP)
  target_include_directories(re2 PUBLIC $<BUILD_INTERFACE:${_RE2_SAFECPP_INCLUDE_DIR}>)
  target_compile_definitions(re2 PUBLIC RE2_USE_SAFECPP=1)
endif()
# CMake gives "set_target_properties called with incorrect number of arguments."
# errors if we don't quote ${RE2_HEADERS}, so quote it despite prevailing style.
set_target_properties(re2 PROPERTIES PUBLIC_HEADER "${RE2_HEADERS}")
set_target_properties(re2 PROPERTIES SOVERSION ${SONAME} VERSION ${SONAME}.0.0)
add_library(re2::re2 ALIAS re2)

if(APPLE AND RE2_BUILD_FRAMEWORK)
  set_target_properties(re2 PROPERTIES
                        FRAMEWORK TRUE
                        FRAMEWORK_VERSION A
                        MACOSX_FRAMEWORK_IDENTIFIER com.googlesource.code.re2)
endif()

if(UNIX)
  target_link_libraries(re2 PUBLIC Threads::Threads)
endif()

if(RE2_USE_ICU)
  target_link_libraries(re2 PUBLIC ICU::uc)
endif()

option(RE2_VERIFY_NO_STDLIB "Build a consumer without a C++ standard library" ON)
if(RE2_VERIFY_NO_STDLIB)
  add_executable(re2_no_stdlib_test re2/testing/no_stdlib_test.cc)
  target_compile_options(re2_no_stdlib_test PRIVATE -fno-exceptions -fno-rtti)
  target_link_libraries(re2_no_stdlib_test PRIVATE re2)
  re2_no_stdlib(re2_no_stdlib_test)
  add_test(NAME no_stdlib COMMAND re2_no_stdlib_test)
  add_executable(re2_rw_mutex_test re2/testing/rw_mutex_test.cc)
  target_compile_options(re2_rw_mutex_test PRIVATE -fno-exceptions -fno-rtti)
  target_link_libraries(re2_rw_mutex_test PRIVATE re2)
  re2_no_stdlib(re2_rw_mutex_test)
  add_test(NAME rw_mutex COMMAND re2_rw_mutex_test)
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_test(NAME no_stdlib_dependencies COMMAND ${CMAKE_COMMAND}
      -DARTIFACT=$<TARGET_FILE:re2_no_stdlib_test> -DLIBRARY=$<TARGET_FILE:re2>
      -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNoStdlib.cmake)
  endif()
endif()

option(RE2_RUNTIME_BENCHMARK "Build the standalone runtime migration benchmark" OFF)
if(RE2_RUNTIME_BENCHMARK)
  add_executable(re2_runtime_benchmark re2/testing/runtime_benchmark.cc)
  target_compile_options(re2_runtime_benchmark PRIVATE -fno-exceptions -fno-rtti)
  target_link_libraries(re2_runtime_benchmark PRIVATE re2)
  re2_no_stdlib(re2_runtime_benchmark)
endif()

if(RE2_BUILD_TESTING OR RE2_TEST OR RE2_BENCHMARK)
  set(TESTING_SOURCES
      re2/testing/backtrack.cc
      re2/testing/dump.cc
      re2/testing/exhaustive_tester.cc
      re2/testing/null_walker.cc
      re2/testing/regexp_generator.cc
      re2/testing/string_generator.cc
      re2/testing/tester.cc
      util/pcre.cc
      )

  add_library(testing STATIC ${TESTING_SOURCES})
  if(BUILD_SHARED_LIBS AND WIN32)
    target_compile_definitions(testing PRIVATE -DRE2_BUILD_TESTING_DLL)
  endif()
  target_compile_features(testing PUBLIC ${RE2_CXX_VERSION})
  target_link_libraries(testing PUBLIC re2 GTest::gtest)

  if(RE2_BUILD_TESTING OR RE2_TEST)
    if(NOT TARGET GTest::gtest)
      find_package(GTest REQUIRED)
    endif()

    set(TEST_TARGETS
        charclass_test
        compile_test
        filtered_re2_test
        mimics_pcre_test
        parse_test
        possible_match_test
        re2_test
        re2_arg_test
        regexp_test
        required_prefix_test
        search_test
        set_test
        simplify_test
        string_generator_test

        dfa_test
        exhaustive1_test
        exhaustive2_test
        exhaustive3_test
        exhaustive_test
        random_test
        )

    foreach(target ${TEST_TARGETS})
      add_executable(${target} re2/testing/${target}.cc)
      if(BUILD_SHARED_LIBS AND WIN32)
        target_compile_definitions(${target} PRIVATE -DRE2_CONSUME_TESTING_DLL)
      endif()
      target_compile_features(${target} PUBLIC ${RE2_CXX_VERSION})
      target_link_libraries(${target} PUBLIC re2 testing GTest::gtest_main ${EXTRA_TARGET_LINK_LIBRARIES})
      add_test(NAME ${target} COMMAND ${target})
    endforeach()
  endif()

  if(RE2_BUILD_TESTING OR RE2_BENCHMARK)
    if(NOT TARGET benchmark::benchmark)
      find_package(benchmark REQUIRED)
    endif()
    set(BENCHMARK_TARGETS
        regexp_benchmark
        )
    foreach(target ${BENCHMARK_TARGETS})
      add_executable(${target} re2/testing/${target}.cc)
      if(BUILD_SHARED_LIBS AND WIN32)
        target_compile_definitions(${target} PRIVATE -DRE2_CONSUME_TESTING_DLL)
      endif()
      target_compile_features(${target} PUBLIC ${RE2_CXX_VERSION})
      target_link_libraries(${target} PUBLIC testing re2 benchmark::benchmark_main ${EXTRA_TARGET_LINK_LIBRARIES})
    endforeach()
  endif()
endif()

if(RE2_INSTALL)
  install(TARGETS re2
          EXPORT re2Targets
          ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
          LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
          RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
          FRAMEWORK DESTINATION ${CMAKE_INSTALL_LIBDIR}
          PUBLIC_HEADER DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/re2
          INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
  install(DIRECTORY third_party/containa/container DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/third_party/containa FILES_MATCHING PATTERN "*.hpp")
  install(FILES third_party/smallstring/smallstring.hpp DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/third_party/smallstring)
  install(DIRECTORY third_party/fmt/include/fmt DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/third_party/fmt/include FILES_MATCHING PATTERN "*.h")
  install(FILES third_party/containa/LICENSE DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/re2 RENAME Containa-LICENSE)
  install(FILES third_party/smallstring/LICENSE.txt DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/re2 RENAME SmallString-LICENSE)
  install(FILES third_party/fmt/LICENSE DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/re2 RENAME fmt-LICENSE)
  install(EXPORT re2Targets
          DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/re2
          NAMESPACE re2::)

  configure_package_config_file(${CMAKE_CURRENT_SOURCE_DIR}/re2Config.cmake.in
                                ${CMAKE_CURRENT_BINARY_DIR}/re2Config.cmake
                                INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/re2)
  write_basic_package_version_file(${CMAKE_CURRENT_BINARY_DIR}/re2ConfigVersion.cmake
                                   VERSION ${SONAME}.0.0
                                   COMPATIBILITY SameMajorVersion)

  install(FILES ${CMAKE_CURRENT_BINARY_DIR}/re2Config.cmake
                ${CMAKE_CURRENT_BINARY_DIR}/re2ConfigVersion.cmake
          DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/re2)

  configure_file(${CMAKE_CURRENT_SOURCE_DIR}/re2.pc.in
                 ${CMAKE_CURRENT_BINARY_DIR}/re2.pc
                 @ONLY)

  install(FILES ${CMAKE_CURRENT_BINARY_DIR}/re2.pc
          DESTINATION ${CMAKE_INSTALL_LIBDIR}/pkgconfig)
endif()
