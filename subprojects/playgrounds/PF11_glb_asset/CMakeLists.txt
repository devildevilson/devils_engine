add_executable(PF11_glb_asset main.cpp model_asset.cpp viewer.cpp)
find_package(PNG REQUIRED)
target_link_libraries(PF11_glb_asset PRIVATE
  devils_engine::cgltf devils_engine::demiurg devils_engine::playground_cli devils_engine::playground_common
  devils_engine::input devils_engine::painter devils_engine::utils glm::glm PNG::PNG
  Vulkan::Headers GPUOpen::VulkanMemoryAllocator VulkanMemoryAllocator-Hpp::VulkanMemoryAllocator-Hpp)
target_compile_definitions(PF11_glb_asset PRIVATE
  PF11_RESOURCE_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/resources"
  PF11_DEFAULT_MODEL="${PROJECT_SOURCE_DIR}/exclude/cyber_girl.glb")
set_target_properties(PF11_glb_asset PROPERTIES
  RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/subprojects/playgrounds/PF11_glb_asset/bin")
