# Civitas benchmarks. Built when CIVITAS_BUILD_BENCHMARKS=ON (default).
# All three link the host library and are safe to run repeatedly; they clean
# up their temporary run directories on exit.

add_executable(civitas_bench_sim bench_sim_throughput.cpp)
target_link_libraries(civitas_bench_sim PRIVATE civitas_host)
target_include_directories(civitas_bench_sim PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/..)

add_executable(civitas_bench_determinism bench_determinism.cpp)
target_link_libraries(civitas_bench_determinism PRIVATE civitas_host)
target_include_directories(civitas_bench_determinism PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/..)

add_executable(civitas_bench_distributed bench_distributed.cpp)
target_link_libraries(civitas_bench_distributed PRIVATE civitas_host)
target_include_directories(civitas_bench_distributed PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/..)