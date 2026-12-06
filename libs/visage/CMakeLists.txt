cmake_minimum_required(VERSION 3.25)

include(FetchContent)

project(
  devils_visage
  VERSION 0.1
  LANGUAGES CXX
)

set(SRC_LIST
  src/visage/font.cpp
  src/visage/header.cpp
  src/visage/render_output.cpp
  src/visage/system.cpp
  src/visage/user_interface.cpp
  src/visage/world_panels.cpp
  src/visage/font_atlas_packer.cpp
  src/visage/font_resource.cpp
  src/visage/world_ui.cpp
)

set(HDR_LIST
  include/devils_engine/visage/budget.h
  include/devils_engine/visage/font.h
  include/devils_engine/visage/header.h
  include/devils_engine/visage/system.h
  include/devils_engine/visage/user_interface.h
  include/devils_engine/visage/world_panels.h
  include/devils_engine/visage/font_atlas_packer.h
  include/devils_engine/visage/font_resource.h
  include/devils_engine/visage/world_ui.h
)

add_library(devils_visage ${SRC_LIST} ${HDR_LIST})
target_link_libraries(devils_visage
  PUBLIC devils_engine::options devils_engine::utils devils_engine::bindings_base
         devils_engine::painter devils_engine::demiurg
  PRIVATE Vulkan::Headers GPUOpen::VulkanMemoryAllocator VulkanMemoryAllocator-Hpp::VulkanMemoryAllocator-Hpp
          devils_engine::catalogue devils_engine::bindings msdfgen::msdfgen
          msdf-atlas-gen::msdf-atlas-gen glm::glm)
target_include_directories(devils_visage PUBLIC "$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include/>" "$<BUILD_INTERFACE:${nuklear_SOURCE_DIR}>")
target_include_directories(devils_visage PRIVATE "$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include/devils_engine/visage>" "${nuklear_SOURCE_DIR}")

add_library(devils_engine::visage ALIAS devils_visage)
