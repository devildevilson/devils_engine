add_library(submarine_coop_jolt STATIC jolt_runtime.cpp)
target_link_libraries(submarine_coop_jolt PRIVATE Jolt::Jolt devils_engine::options devils_engine::utils)

add_library(submarine_coop_simulation STATIC simulation.cpp)
target_link_libraries(submarine_coop_simulation PUBLIC gn09_world glm::glm submarine_coop_jolt
  PRIVATE Jolt::Jolt devils_engine::options devils_engine::utils)

add_library(submarine_coop_exterior_view STATIC exterior_view.cpp)
target_link_libraries(submarine_coop_exterior_view PUBLIC submarine_coop_simulation devils_engine::playground_chunk_viewer)

add_executable(submarine_coop main.cpp)
target_link_libraries(submarine_coop PRIVATE submarine_coop_exterior_view devils_engine::playground_cli devils_engine::utils)

set(submarine_coop_bin_dir "${devils_engine_BINARY_DIR}/subprojects/submarine_coop/bin")
set_target_properties(submarine_coop PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${submarine_coop_bin_dir}")

add_library(submarine_coop_interior_model STATIC ship.cpp interior.cpp interior_station.cpp console.cpp interior_demo.cpp sonar.cpp)
target_link_libraries(submarine_coop_interior_model PUBLIC glm::glm submarine_coop_jolt devils_engine::utils
  PRIVATE Jolt::Jolt devils_engine::options)

add_library(submarine_coop_interior_view STATIC interior_scene.cpp interior_screens.cpp interior_models.cpp)
target_link_libraries(submarine_coop_interior_view PUBLIC submarine_coop_interior_model phy03_primitive_view
  PRIVATE devils_engine::playground_common devils_engine::utils
  devils_engine::visage devils_engine::painter
  Vulkan::Headers GPUOpen::VulkanMemoryAllocator VulkanMemoryAllocator-Hpp::VulkanMemoryAllocator-Hpp)
target_include_directories(submarine_coop_interior_view PRIVATE "${nuklear_SOURCE_DIR}")
add_executable(submarine_coop_interior interior_viewer.cpp)
target_link_libraries(submarine_coop_interior PRIVATE submarine_coop_interior_view
  devils_engine::playground_cli devils_engine::playground_common devils_engine::input devils_engine::utils)
target_compile_definitions(submarine_coop_interior PRIVATE
  SUBMARINE_INTERIOR_RESOURCES="${CMAKE_CURRENT_SOURCE_DIR}/resources/interior"
  SUBMARINE_DECK_RESOURCES="${CMAKE_CURRENT_SOURCE_DIR}/resources/deck"
  PHY03_ROOM_RESOURCES="${CMAKE_CURRENT_SOURCE_DIR}/../playgrounds/PHY03_ragdoll/resources"
  PLAYGROUND_COMMON_RESOURCES="${CMAKE_CURRENT_SOURCE_DIR}/../playgrounds/common/resources")
set_target_properties(submarine_coop_interior PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${submarine_coop_bin_dir}")

add_library(submarine_coop_voyage_model STATIC voyage.cpp)
target_link_libraries(submarine_coop_voyage_model PUBLIC submarine_coop_simulation submarine_coop_interior_model)

add_executable(submarine_coop_voyage voyage_main.cpp)
target_link_libraries(submarine_coop_voyage PRIVATE submarine_coop_voyage_model submarine_coop_exterior_view
  submarine_coop_interior_view devils_engine::playground_cli devils_engine::input devils_engine::utils)
target_compile_definitions(submarine_coop_voyage PRIVATE
  SUBMARINE_VOYAGE_RESOURCES="${CMAKE_CURRENT_SOURCE_DIR}/resources/voyage"
  SUBMARINE_DECK_RESOURCES="${CMAKE_CURRENT_SOURCE_DIR}/resources/deck")
set_target_properties(submarine_coop_voyage PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${submarine_coop_bin_dir}")

if (DEVILS_ENGINE_BUILD_TESTS)
  add_executable(submarine_coop_verify verify.cpp)
  target_link_libraries(submarine_coop_verify PRIVATE submarine_coop_voyage_model devils_engine::utils)
  set_target_properties(submarine_coop_verify PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${submarine_coop_bin_dir}")
  devils_add_test(NAME submarine_coop_world_verify COMMAND submarine_coop_verify)
  set_tests_properties(submarine_coop_world_verify PROPERTIES LABELS devils_engine TIMEOUT 120)
  devils_add_test(NAME submarine_coop_docking_verify COMMAND $<TARGET_FILE:submarine_coop_verify> --docking)
  set_tests_properties(submarine_coop_docking_verify PROPERTIES LABELS devils_engine TIMEOUT 120)

  add_executable(submarine_coop_interior_verify interior_verify.cpp)
  target_link_libraries(submarine_coop_interior_verify PRIVATE submarine_coop_interior_model devils_engine::utils)
  set_target_properties(submarine_coop_interior_verify PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${submarine_coop_bin_dir}")
  devils_add_test(NAME submarine_coop_interior_verify COMMAND submarine_coop_interior_verify)
  set_tests_properties(submarine_coop_interior_verify PROPERTIES LABELS devils_engine TIMEOUT 20)
endif()
