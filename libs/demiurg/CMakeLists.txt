cmake_minimum_required(VERSION 3.25)

project(
  devils_demiurg
  VERSION 0.1
  LANGUAGES CXX
)

set(SRC_LIST
  src/demiurg/catalogue_domain.cpp
  src/demiurg/resource_manifest.cpp
  src/demiurg/resource_system.cpp
  src/demiurg/folder_module.cpp
  src/demiurg/modules_listing.cpp
  src/demiurg/zip_module.cpp
  src/demiurg/module_system.cpp
  src/demiurg/module_profile.cpp
  src/demiurg/resource_loader.cpp
  src/demiurg/synchronous_loader.cpp
)

set(HDR_LIST
  include/devils_engine/demiurg/catalogue_domain.h
  include/devils_engine/demiurg/resource_base.h
  include/devils_engine/demiurg/resource_access_scope.h
  include/devils_engine/demiurg/resource_manifest.h
  include/devils_engine/demiurg/resource_system.h
  include/devils_engine/demiurg/module_interface.h
  include/devils_engine/demiurg/folder_module.h
  include/devils_engine/demiurg/modules_listing.h
  include/devils_engine/demiurg/zip_module.h
  include/devils_engine/demiurg/module_system.h
  include/devils_engine/demiurg/module_profile.h
  include/devils_engine/demiurg/resource_loader.h
  include/devils_engine/demiurg/synchronous_loader.h)

add_library(devils_demiurg ${SRC_LIST} ${HDR_LIST})
target_link_libraries(devils_demiurg PUBLIC devils_engine::options devils_engine::utils devils_engine::catalogue PRIVATE miniz tavl)
target_include_directories(devils_demiurg PUBLIC "$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include/>")
target_include_directories(devils_demiurg PRIVATE "$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include/devils_engine/demiurg>")

add_library(devils_engine::demiurg ALIAS devils_demiurg)
