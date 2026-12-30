cmake_minimum_required(VERSION 3.20)
project(civitas VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(CIVITAS_ENABLE_CUDA "Build optional CUDA compute backend (requires nvcc)" OFF)
option(CIVITAS_BUILD_TESTS "Build Civitas test suite" ON)
option(CIVITAS_BUILD_BENCHMARKS "Build Civitas benchmarks" ON)

find_package(ZLIB REQUIRED)
find_package(Threads REQUIRED)

add_library(civitas_options INTERFACE)
target_compile_options(civitas_options INTERFACE
  $<$<CXX_COMPILER_ID:GNU,Clang>:-Wall -Wextra -Wpedantic>)
target_compile_definitions(civitas_options INTERFACE CIVITAS_VERSION="${PROJECT_VERSION}")

set(CIVITAS_ENGINE_SOURCES
  engine/core/json.cpp
  engine/core/hash.cpp
  engine/core/random.cpp
  engine/core/event_kernel.cpp
  engine/core/engine.cpp
  engine/core/invariants.cpp
  engine/world/world.cpp
  engine/events/domain_events.cpp
  engine/metrics/metrics.cpp
  engine/agents/agents.cpp
  engine/mobility/mobility.cpp
  engine/economy/economy.cpp
  engine/services/services.cpp
  engine/environment/environment.cpp
  engine/policies/policies.cpp
  engine/plugins/plugin_manager.cpp
  engine/persistence/persistence.cpp
  compute/cpu/cpu_backend.cpp
  formats/io.cpp
  formats/city-schema/city_schema.cpp
  formats/scenario-schema/scenario_schema.cpp
  formats/result-schema/result_schema.cpp
)

if(CIVITAS_ENABLE_CUDA)
  include(CheckLanguage)
  check_language(CUDA)
  if(CMAKE_CUDA_COMPILER)
    enable_language(CUDA)
    list(APPEND CIVITAS_ENGINE_SOURCES compute/cuda/cuda_backend.cu compute/cuda/cuda_kernels.cu)
    set(CIVITAS_WITH_CUDA ON)
  else()
    message(WARNING "CIVITAS_ENABLE_CUDA=ON but no CUDA compiler was found; building CPU fallback backend only")
    set(CIVITAS_WITH_CUDA OFF)
  endif()
else()
  set(CIVITAS_WITH_CUDA OFF)
endif()

if(NOT CIVITAS_WITH_CUDA)
  list(APPEND CIVITAS_ENGINE_SOURCES compute/cpu/cuda_stub.cpp)
endif()

add_library(civitas_engine STATIC ${CIVITAS_ENGINE_SOURCES})
target_include_directories(civitas_engine PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(civitas_engine PUBLIC ZLIB::ZLIB Threads::Threads civitas_options)
target_compile_definitions(civitas_engine PUBLIC $<$<BOOL:${CIVITAS_WITH_CUDA}>:CIVITAS_WITH_CUDA=1>)
if(CIVITAS_WITH_CUDA)
  set_target_properties(civitas_engine PROPERTIES CUDA_STANDARD 17 CUDA_STANDARD_REQUIRED ON)
  target_compile_options(civitas_engine PRIVATE $<$<COMPILE_LANGUAGE:CUDA>:-O2>)
endif()

add_library(civitas_distributed STATIC
  distributed/partitioning/partitioning.cpp
  distributed/recovery/recovery.cpp
  distributed/transport/protocol.cpp
  distributed/transport/worker_client.cpp
  distributed/transport/worker_server.cpp
  distributed/transport/distributed_backend.cpp
)
target_link_libraries(civitas_distributed PUBLIC civitas_engine)
target_include_directories(civitas_distributed PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

add_library(civitas_host STATIC apps/common/sim_host.cpp)
target_link_libraries(civitas_host PUBLIC civitas_distributed civitas_engine)
target_include_directories(civitas_host PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

add_executable(civitas-cli apps/civitas-cli/main.cpp)
target_link_libraries(civitas-cli PRIVATE civitas_host)
set_target_properties(civitas-cli PROPERTIES OUTPUT_NAME civitas)

add_executable(civitas-viewer apps/civitas-viewer/main.cpp)
target_link_libraries(civitas-viewer PRIVATE civitas_host)
target_compile_definitions(civitas-viewer PRIVATE
  CIVITAS_SOURCE_WEB_DIR="${CMAKE_CURRENT_SOURCE_DIR}/apps/civitas-viewer/web")

include(GNUInstallDirs)
install(TARGETS civitas-cli civitas-viewer RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(DIRECTORY apps/civitas-viewer/web/ DESTINATION ${CMAKE_INSTALL_DATADIR}/civitas-viewer)

option(CIVITAS_BUILD_EXAMPLES "Build example plugins" ON)
if(CIVITAS_BUILD_EXAMPLES)
  add_library(civitas_plugin_green_advisor MODULE examples/plugins/green_advisor.cpp)
  target_include_directories(civitas_plugin_green_advisor PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
  set_target_properties(civitas_plugin_green_advisor PROPERTIES
    OUTPUT_NAME green_advisor
    LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/plugins)
  install(TARGETS civitas_plugin_green_advisor LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}/civitas/plugins)
endif()

if(CIVITAS_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
if(CIVITAS_BUILD_BENCHMARKS)
  add_subdirectory(benchmarks)
endif()
