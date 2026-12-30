# Civitas test suite: lightweight custom harness (no external dependencies),
# registered with CTest. Each binary exits non-zero when any check fails.

add_executable(civitas_test_core test_core.cpp)
target_link_libraries(civitas_test_core PRIVATE civitas_engine civitas_options)
target_compile_definitions(civitas_test_core PRIVATE CIVITAS_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/..")
add_test(NAME core COMMAND civitas_test_core)

add_executable(civitas_test_formats test_formats.cpp)
target_link_libraries(civitas_test_formats PRIVATE civitas_engine civitas_options)
add_test(NAME formats COMMAND civitas_test_formats)

add_executable(civitas_test_simulation test_simulation.cpp)
target_link_libraries(civitas_test_simulation PRIVATE civitas_host civitas_engine civitas_options)
add_test(NAME simulation COMMAND civitas_test_simulation)

add_executable(civitas_test_compute test_compute.cpp)
target_link_libraries(civitas_test_compute PRIVATE civitas_engine civitas_distributed civitas_options)
add_test(NAME compute COMMAND civitas_test_compute)

add_executable(civitas_test_distributed test_distributed.cpp)
target_link_libraries(civitas_test_distributed PRIVATE civitas_host civitas_distributed civitas_engine civitas_options)
add_test(NAME distributed COMMAND civitas_test_distributed)

add_executable(civitas_test_plugins test_plugins.cpp)
target_link_libraries(civitas_test_plugins PRIVATE civitas_host civitas_engine civitas_options ${CMAKE_DL_LIBS})
if(TARGET civitas_plugin_green_advisor)
  target_compile_definitions(civitas_test_plugins PRIVATE
    CIVITAS_TEST_PLUGIN_PATH="$<TARGET_FILE:civitas_plugin_green_advisor>")
  add_dependencies(civitas_test_plugins civitas_plugin_green_advisor)
endif()
add_test(NAME plugins COMMAND civitas_test_plugins)
