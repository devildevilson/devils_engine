cmake_minimum_required(VERSION 3.30)

add_library(phy05_compartments STATIC lab.cpp layout.cpp model_import.cpp hull_grid.cpp ragdoll.cpp)
target_link_libraries(phy05_compartments PUBLIC devils_engine::kinesis Jolt::Jolt PRIVATE devils_engine::options devils_engine::utils
  devils_engine::bindings_base devils_engine::playground_resources devils_engine::cgltf)
target_compile_definitions(phy05_compartments PRIVATE PHY05_RESOURCES="${CMAKE_CURRENT_SOURCE_DIR}/resources")

add_executable(PHY05_submarine_compartments main.cpp viewer.cpp)
target_link_libraries(PHY05_submarine_compartments PRIVATE phy05_compartments
  devils_engine::playground_cli devils_engine::playground_common devils_engine::input devils_engine::painter
  devils_engine::options devils_engine::utils glm::glm
  Vulkan::Headers GPUOpen::VulkanMemoryAllocator VulkanMemoryAllocator-Hpp::VulkanMemoryAllocator-Hpp)
target_compile_definitions(PHY05_submarine_compartments PRIVATE PHY05_RESOURCES="${CMAKE_CURRENT_SOURCE_DIR}/resources")
set(phy05_bin "${devils_engine_BINARY_DIR}/subprojects/playgrounds/PHY05_submarine_compartments/bin")
set_target_properties(PHY05_submarine_compartments PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${phy05_bin}")

if (DEVILS_ENGINE_BUILD_TESTS)
  add_executable(PHY05_submarine_compartments_verify verify.cpp)
  target_link_libraries(PHY05_submarine_compartments_verify PRIVATE phy05_compartments
    devils_engine::options devils_engine::utils)
  set_target_properties(PHY05_submarine_compartments_verify PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${phy05_bin}")
  devils_add_test(NAME PHY05_submarine_compartments_verify COMMAND PHY05_submarine_compartments_verify
    "${CMAKE_CURRENT_SOURCE_DIR}/resources/layout/single_corridor.tavl"
    "${CMAKE_CURRENT_SOURCE_DIR}/resources/layout/imported_decks.tavl"
    "${CMAKE_CURRENT_SOURCE_DIR}/resources/layout/coastal_boat.tavl"
    "${CMAKE_CURRENT_SOURCE_DIR}/resources/layout/round_hull.tavl"
    "${CMAKE_CURRENT_SOURCE_DIR}/resources/layout/sail_hull.tavl"
    "${CMAKE_CURRENT_SOURCE_DIR}/resources/layout/tower_hull.tavl")
  set_tests_properties(PHY05_submarine_compartments_verify PROPERTIES LABELS devils_engine TIMEOUT 60)
endif()
