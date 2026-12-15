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

add_library(randomx-service-core STATIC
src/service.cpp
src/service_worker.cpp
src/seed_slots.cpp
src/thread_pool.cpp)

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

# Regression test for the ThreadPool::reseed() mutual-deadlock incident.
# Shares the same service/thread-pool/worker sources as the main binary
# (minus main.cpp) so it exercises the real production code path through
# the real HTTP server, not a mock.
enable_testing()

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

if(UNIX)
  add_executable(randomx-service-test-many_connections src/test_many_connections.cpp)
  set_property(TARGET randomx-service-test-many_connections PROPERTY CXX_STANDARD 11)
  target_link_libraries(randomx-service-test-many_connections PRIVATE randomx-service-core)
  add_test(NAME many_connections COMMAND randomx-service-test-many_connections)
  set_tests_properties(many_connections PROPERTIES TIMEOUT 300)

  add_executable(randomx-service-test-http_hardening src/test_http_hardening.cpp)
  set_property(TARGET randomx-service-test-http_hardening PROPERTY CXX_STANDARD 11)
  target_link_libraries(randomx-service-test-http_hardening PRIVATE randomx-service-core)
  add_test(NAME http_hardening COMMAND randomx-service-test-http_hardening)
  set_tests_properties(http_hardening PROPERTIES TIMEOUT 300)

  add_executable(randomx-service-test-fd_exhaustion src/test_fd_exhaustion.cpp)
  set_property(TARGET randomx-service-test-fd_exhaustion PROPERTY CXX_STANDARD 11)
  target_link_libraries(randomx-service-test-fd_exhaustion PRIVATE randomx-service-core)
  add_test(NAME fd_exhaustion COMMAND randomx-service-test-fd_exhaustion)
  set_tests_properties(fd_exhaustion PROPERTIES TIMEOUT 300)

  add_executable(randomx-service-test-light_fallback src/test_light_fallback.cpp)
  set_property(TARGET randomx-service-test-light_fallback PROPERTY CXX_STANDARD 11)
  target_link_libraries(randomx-service-test-light_fallback PRIVATE randomx-service-core)
  add_test(NAME light_fallback COMMAND randomx-service-test-light_fallback)
  set_tests_properties(light_fallback PROPERTIES TIMEOUT 300 SKIP_RETURN_CODE 77)

  add_executable(randomx-service-test-slow_clients src/test_slow_clients.cpp)
  set_property(TARGET randomx-service-test-slow_clients PROPERTY CXX_STANDARD 11)
  target_link_libraries(randomx-service-test-slow_clients PRIVATE randomx-service-core)
  add_test(NAME slow_clients COMMAND randomx-service-test-slow_clients)
  set_tests_properties(slow_clients PROPERTIES TIMEOUT 300)

  add_executable(randomx-service-test-abandoned_requests src/test_abandoned_requests.cpp)
  set_property(TARGET randomx-service-test-abandoned_requests PROPERTY CXX_STANDARD 11)
  target_link_libraries(randomx-service-test-abandoned_requests PRIVATE randomx-service-core)
  add_test(NAME abandoned_requests COMMAND randomx-service-test-abandoned_requests)
  set_tests_properties(abandoned_requests PROPERTIES TIMEOUT 300)

  add_executable(randomx-service-test-oversized_bodies src/test_oversized_bodies.cpp)
  set_property(TARGET randomx-service-test-oversized_bodies PROPERTY CXX_STANDARD 11)
  target_link_libraries(randomx-service-test-oversized_bodies PRIVATE randomx-service-core)
  add_test(NAME oversized_bodies COMMAND randomx-service-test-oversized_bodies)
  set_tests_properties(oversized_bodies PROPERTIES TIMEOUT 300)

  add_executable(randomx-service-test-status_lines src/test_status_lines.cpp)
  set_property(TARGET randomx-service-test-status_lines PROPERTY CXX_STANDARD 11)
  target_link_libraries(randomx-service-test-status_lines PRIVATE randomx-service-core)
  add_test(NAME status_lines COMMAND randomx-service-test-status_lines)
  set_tests_properties(status_lines PROPERTIES TIMEOUT 300)

  add_executable(randomx-service-test-empty_seed src/test_empty_seed.cpp)
  set_property(TARGET randomx-service-test-empty_seed PROPERTY CXX_STANDARD 11)
  target_link_libraries(randomx-service-test-empty_seed PRIVATE randomx-service-core)
  add_test(NAME empty_seed COMMAND randomx-service-test-empty_seed)
  set_tests_properties(empty_seed PROPERTIES TIMEOUT 300)

  add_executable(randomx-service-test-reseed_keepalive src/test_reseed_keepalive.cpp)
  set_property(TARGET randomx-service-test-reseed_keepalive PROPERTY CXX_STANDARD 11)
  target_link_libraries(randomx-service-test-reseed_keepalive PRIVATE randomx-service-core)
  add_test(NAME reseed_keepalive COMMAND randomx-service-test-reseed_keepalive)
  set_tests_properties(reseed_keepalive PROPERTIES TIMEOUT 300)

  add_executable(randomx-service-test-slot_builds src/test_slot_builds.cpp)
  set_property(TARGET randomx-service-test-slot_builds PROPERTY CXX_STANDARD 11)
  target_link_libraries(randomx-service-test-slot_builds PRIVATE randomx-service-core)
  add_test(NAME slot_builds COMMAND randomx-service-test-slot_builds)
  set_tests_properties(slot_builds PROPERTIES TIMEOUT 300)

  add_executable(randomx-service-test-seed_being_built src/test_seed_being_built.cpp)
  set_property(TARGET randomx-service-test-seed_being_built PROPERTY CXX_STANDARD 11)
  target_link_libraries(randomx-service-test-seed_being_built PRIVATE randomx-service-core)
  add_test(NAME seed_being_built COMMAND randomx-service-test-seed_being_built)
  set_tests_properties(seed_being_built PROPERTIES TIMEOUT 300)

  add_executable(randomx-service-test-request_smuggling src/test_request_smuggling.cpp)
  set_property(TARGET randomx-service-test-request_smuggling PROPERTY CXX_STANDARD 11)
  target_link_libraries(randomx-service-test-request_smuggling PRIVATE randomx-service-core)
  add_test(NAME request_smuggling COMMAND randomx-service-test-request_smuggling)
  set_tests_properties(request_smuggling PROPERTIES TIMEOUT 300)

  add_executable(randomx-service-test-seed_waiters src/test_seed_waiters.cpp)
  set_property(TARGET randomx-service-test-seed_waiters PROPERTY CXX_STANDARD 11)
  target_link_libraries(randomx-service-test-seed_waiters PRIVATE randomx-service-core)
  add_test(NAME seed_waiters COMMAND randomx-service-test-seed_waiters)
  set_tests_properties(seed_waiters PROPERTIES TIMEOUT 300)

  add_executable(randomx-service-test-build_nice src/test_build_nice.cpp)
  set_property(TARGET randomx-service-test-build_nice PROPERTY CXX_STANDARD 11)
  target_link_libraries(randomx-service-test-build_nice PRIVATE randomx-service-core)
  add_test(NAME build_nice COMMAND randomx-service-test-build_nice)
  set_tests_properties(build_nice PROPERTIES TIMEOUT 300)

  add_executable(randomx-service-test-access_log src/test_access_log.cpp)
  set_property(TARGET randomx-service-test-access_log PROPERTY CXX_STANDARD 11)
  target_link_libraries(randomx-service-test-access_log PRIVATE randomx-service-core)
  add_test(NAME access_log COMMAND randomx-service-test-access_log)
  set_tests_properties(access_log PROPERTIES TIMEOUT 300)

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
