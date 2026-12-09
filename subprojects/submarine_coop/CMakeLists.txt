add_library(submarine_coop_simulation STATIC simulation.cpp)
# simulation.h exposes the chunk streamer's types (devils_engine/playground/chunk_streaming.h).
target_link_libraries(submarine_coop_simulation PUBLIC gn09_world devils_engine::playground_streaming glm::glm devils_engine::kinesis Jolt::Jolt
  PRIVATE devils_engine::options devils_engine::utils)

add_library(submarine_coop_exterior_view STATIC exterior_view.cpp)
target_link_libraries(submarine_coop_exterior_view PUBLIC submarine_coop_simulation devils_engine::playground_chunk_viewer)

# The boat set from disk: TAVL + GLB, rooms, openings and the plating grid (copied from PHY05, which stays frozen), and
# its structure and walk in the interior physics world (boat_hull).
add_library(submarine_coop_boat_design STATIC boat_design.cpp boat_import.cpp boat_plating.cpp boat_hull.cpp boat_water.cpp boat_crew.cpp)
target_link_libraries(submarine_coop_boat_design PUBLIC Jolt::Jolt devils_engine::kinesis glm::glm
  PRIVATE devils_engine::utils devils_engine::bindings_base devils_engine::cgltf)
target_compile_definitions(submarine_coop_boat_design PUBLIC SUBMARINE_BOATS="${CMAKE_CURRENT_SOURCE_DIR}/resources/boats")

set(submarine_coop_bin_dir "${devils_engine_BINARY_DIR}/subprojects/submarine_coop/bin")

add_library(submarine_coop_interior_model STATIC components.h ship.cpp interior.cpp interior_station.cpp cabin_geometry.cpp console.cpp
  interior_demo.cpp sonar.cpp)
target_link_libraries(submarine_coop_interior_model PUBLIC submarine_coop_boat_design glm::glm devils_engine::aesthetics devils_engine::kinesis Jolt::Jolt devils_engine::utils
  PRIVATE devils_engine::options devils_engine::bindings_base)

# The cabin module: post table and screen scripts, read through the playground resource registry.
add_library(submarine_coop_cabin STATIC cabin_resources.cpp)
target_link_libraries(submarine_coop_cabin PUBLIC submarine_coop_interior_model devils_engine::playground_resources
  PRIVATE devils_engine::bindings_base devils_engine::utils)
target_compile_definitions(submarine_coop_cabin PUBLIC SUBMARINE_CABIN_RESOURCES="${CMAKE_CURRENT_SOURCE_DIR}/resources/cabin")

# The Lua panels of the posts (visage::world_panels).
add_library(submarine_coop_panels STATIC cabin_panels.cpp)
target_link_libraries(submarine_coop_panels PUBLIC submarine_coop_cabin devils_engine::visage
  PRIVATE devils_engine::bindings_base devils_engine::utils)

add_library(submarine_coop_interior_view STATIC interior_scene.cpp interior_screens.cpp interior_models.cpp)
target_link_libraries(submarine_coop_interior_view PUBLIC submarine_coop_panels phy03_primitive_view
  PRIVATE devils_engine::playground_common devils_engine::utils
  devils_engine::visage devils_engine::painter
  Vulkan::Headers GPUOpen::VulkanMemoryAllocator VulkanMemoryAllocator-Hpp::VulkanMemoryAllocator-Hpp)
target_include_directories(submarine_coop_interior_view PRIVATE "${nuklear_SOURCE_DIR}")

add_library(submarine_coop_voyage_model STATIC voyage.cpp)
target_link_libraries(submarine_coop_voyage_model PUBLIC submarine_coop_simulation submarine_coop_interior_model
  submarine_coop_cabin)

# Recorded sessions: the ticks' input, commands and world events, and the replay that waits for the recorded chunks.
add_library(submarine_coop_session STATIC session_tape.cpp)
target_link_libraries(submarine_coop_session PUBLIC submarine_coop_voyage_model PRIVATE devils_engine::aesthetics devils_engine::utils)
# GN09's generator files: the world's part of the content a recording depends on.
target_compile_definitions(submarine_coop_session PRIVATE
  SUBMARINE_WORLD_RESOURCES="${CMAKE_CURRENT_SOURCE_DIR}/../playgrounds/GN09_local_adventure/resources")

# The single game binary: the GN09 world, the boat and its cabin.
add_executable(submarine_coop main.cpp)
target_link_libraries(submarine_coop PRIVATE submarine_coop_session submarine_coop_exterior_view
  submarine_coop_interior_view devils_engine::playground_cli devils_engine::input devils_engine::utils tavl)
target_compile_definitions(submarine_coop PRIVATE
  SUBMARINE_VOYAGE_RESOURCES="${CMAKE_CURRENT_SOURCE_DIR}/resources/voyage"
  SUBMARINE_DECK_RESOURCES="${CMAKE_CURRENT_SOURCE_DIR}/resources/deck"
  SUBMARINE_INPUT_BINDINGS="${CMAKE_CURRENT_SOURCE_DIR}/resources/input/bindings.tavl")
set_target_properties(submarine_coop PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${submarine_coop_bin_dir}")

if (DEVILS_ENGINE_BUILD_TESTS)
  add_executable(submarine_coop_verify verify.cpp)
  target_link_libraries(submarine_coop_verify PRIVATE submarine_coop_session devils_engine::utils)
  set_target_properties(submarine_coop_verify PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${submarine_coop_bin_dir}")
  devils_add_test(NAME submarine_coop_world_verify COMMAND submarine_coop_verify)
  set_tests_properties(submarine_coop_world_verify PROPERTIES LABELS devils_engine TIMEOUT 120)

  add_executable(submarine_coop_boat_verify boat_verify.cpp)
  target_link_libraries(submarine_coop_boat_verify PRIVATE submarine_coop_boat_design devils_engine::utils)
  set_target_properties(submarine_coop_boat_verify PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${submarine_coop_bin_dir}")
  devils_add_test(NAME submarine_coop_boat_verify COMMAND submarine_coop_boat_verify)
  set_tests_properties(submarine_coop_boat_verify PROPERTIES LABELS devils_engine TIMEOUT 30)

  add_executable(submarine_coop_screens_verify screens_verify.cpp)
  target_link_libraries(submarine_coop_screens_verify PRIVATE submarine_coop_panels devils_engine::playground_resources
    devils_engine::utils)
  target_compile_definitions(submarine_coop_screens_verify PRIVATE
    SUBMARINE_DECK_RESOURCES="${CMAKE_CURRENT_SOURCE_DIR}/resources/deck"
    PLAYGROUND_COMMON_RESOURCES="${devils_engine_SOURCE_DIR}/subprojects/playgrounds/common/resources"
    SUBMARINE_SCREENS_PROBE_RESOURCES="${CMAKE_CURRENT_SOURCE_DIR}/verify_resources")
  target_include_directories(submarine_coop_screens_verify PRIVATE "${nuklear_SOURCE_DIR}")
  set_target_properties(submarine_coop_screens_verify PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${submarine_coop_bin_dir}")
  devils_add_test(NAME submarine_coop_screens_verify COMMAND submarine_coop_screens_verify)
  set_tests_properties(submarine_coop_screens_verify PROPERTIES LABELS devils_engine TIMEOUT 30)
endif()
