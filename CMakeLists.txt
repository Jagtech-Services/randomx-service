# Copyright (c) 2020, tevador <tevador@gmail.com>
# 
# All rights reserved.
# 
# Redistribution and use in source and binary forms, with or without modification, are
# permitted provided that the following conditions are met:
# 
# 1. Redistributions of source code must retain the above copyright notice, this list of
#    conditions and the following disclaimer.
# 
# 2. Redistributions in binary form must reproduce the above copyright notice, this list
#    of conditions and the following disclaimer in the documentation and/or other
#    materials provided with the distribution.
# 
# 3. Neither the name of the copyright holder nor the names of its contributors may be
#    used to endorse or promote products derived from this software without specific
#    prior written permission.
# 
# THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND ANY
# EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF
# MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL
# THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
# SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
# PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
# INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT,
# STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF
# THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

cmake_minimum_required(VERSION 3.10)

project(randomx-service)

add_subdirectory("RandomX")

if(NOT Threads_FOUND AND UNIX AND NOT APPLE)
  set(THREADS_PREFER_PTHREAD_FLAG ON)
  find_package(Threads)
endif()

# The service itself, shared by the binary and the tests so the tests
# exercise the real production code through the real HTTP server.
add_library(randomx-service-core STATIC
src/service.cpp
src/service_worker.cpp
src/thread_pool.cpp
src/seed_slots.cpp)
set_property(TARGET randomx-service-core PROPERTY CXX_STANDARD 11)
target_link_libraries(randomx-service-core
  PUBLIC randomx
  PUBLIC ${CMAKE_THREAD_LIBS_INIT})

# What GET /info reports as "build" and "randomx": git describe of this
# repository and of the RandomX submodule, taken when CMake configures the
# build directory.
find_package(Git QUIET)
function(randomx_service_describe dir out)
  set(value "unknown")
  if(GIT_FOUND)
    execute_process(COMMAND ${GIT_EXECUTABLE} describe --tags --always --dirty
      WORKING_DIRECTORY ${dir}
      OUTPUT_VARIABLE described
      OUTPUT_STRIP_TRAILING_WHITESPACE
      ERROR_QUIET
      RESULT_VARIABLE result)
    if(result EQUAL 0 AND described)
      string(REGEX REPLACE "[^A-Za-z0-9._+-]" "_" value "${described}")
    endif()
  endif()
  set(${out} "${value}" PARENT_SCOPE)
endfunction()
randomx_service_describe("${CMAKE_CURRENT_SOURCE_DIR}" RANDOMX_SERVICE_BUILD)
randomx_service_describe("${CMAKE_CURRENT_SOURCE_DIR}/RandomX" RANDOMX_SERVICE_RANDOMX)
message(STATUS "randomx-service build ${RANDOMX_SERVICE_BUILD}, RandomX ${RANDOMX_SERVICE_RANDOMX}")
target_compile_definitions(randomx-service-core PRIVATE
  RANDOMX_SERVICE_BUILD="${RANDOMX_SERVICE_BUILD}"
  RANDOMX_SERVICE_RANDOMX="${RANDOMX_SERVICE_RANDOMX}")

add_executable(${PROJECT_NAME}
src/main.cpp)

set_property(TARGET randomx-service PROPERTY CXX_STANDARD 11)

target_link_libraries(${PROJECT_NAME}
  PRIVATE randomx-service-core)

enable_testing()

# Regression test for the ThreadPool::reseed() mutual-deadlock incident:
# concurrent /seed requests for distinct new seeds must all complete.
add_executable(randomx-service-reseed-test
src/test_reseed_deadlock.cpp)
set_property(TARGET randomx-service-reseed-test PROPERTY CXX_STANDARD 11)
target_link_libraries(randomx-service-reseed-test
  PRIVATE randomx-service-core)

add_test(NAME reseed_deadlock_regression COMMAND randomx-service-reseed-test)
# The test enforces its own 240 s hard watchdog internally; give ctest a
# little extra headroom on top of that before it also steps in.
set_tests_properties(reseed_deadlock_regression PROPERTIES TIMEOUT 300)

# RandomX v1 (rx/0) and v2 (rx/2) reference vectors through the real HTTP
# server, including variant selection and in-place reseeds.
add_executable(randomx-service-algorithms-test
src/test_algorithms.cpp)
set_property(TARGET randomx-service-algorithms-test PROPERTY CXX_STANDARD 11)
target_link_libraries(randomx-service-algorithms-test
  PRIVATE randomx-service-core)
add_test(NAME algorithm_reference_vectors COMMAND randomx-service-algorithms-test)
set_tests_properties(algorithm_reference_vectors PROPERTIES TIMEOUT 300)

# Connection and slot behaviour through the real HTTP server (POSIX: the
# tests use raw sockets).
if(UNIX)
  foreach(test_name reseed_keepalive many_connections slot_builds http_hardening fd_exhaustion light_fallback slow_clients abandoned_requests seed_being_built request_smuggling oversized_bodies status_lines build_nice empty_seed access_log seed_waiters)
    add_executable(randomx-service-test-${test_name} src/test_${test_name}.cpp)
    set_property(TARGET randomx-service-test-${test_name} PROPERTY CXX_STANDARD 11)
    target_link_libraries(randomx-service-test-${test_name}
      PRIVATE randomx-service-core)
    add_test(NAME ${test_name} COMMAND randomx-service-test-${test_name})
    # 77: skipped (light_fallback under a sanitizer).
    set_tests_properties(${test_name} PROPERTIES TIMEOUT 300 SKIP_RETURN_CODE 77)
  endforeach()
endif()

# GNU ld and lld support --wrap. Only the test executable redirects calls.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_CXX_COMPILER_ID MATCHES "^(GNU|Clang)$")
  add_executable(randomx-service-test-http_client src/test_http_client.cpp)
  set_target_properties(randomx-service-test-http_client PROPERTIES
    CXX_STANDARD 11
    LINK_FLAGS "-Wl,--wrap=connect,--wrap=close,--wrap=poll,--wrap=__poll_chk")
  target_link_libraries(randomx-service-test-http_client PRIVATE ${CMAKE_THREAD_LIBS_INIT})
  add_test(NAME http_client COMMAND randomx-service-test-http_client)
  set_tests_properties(http_client PROPERTIES TIMEOUT 30)
endif()
