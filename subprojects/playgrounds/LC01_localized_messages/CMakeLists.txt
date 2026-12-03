add_executable(LC01_localized_messages main.cpp preview.cpp inline_message.cpp)
target_link_libraries(LC01_localized_messages PRIVATE
  devils_engine::lyricist_lua
  devils_engine::lyricist_resources
  devils_engine::playground_cli
  devils_engine::playground_common
  devils_engine::demiurg
  devils_engine::input
  devils_engine::painter
  devils_engine::utils
  devils_engine::visage
  Vulkan::Headers
  GPUOpen::VulkanMemoryAllocator
  VulkanMemoryAllocator-Hpp::VulkanMemoryAllocator-Hpp
)
target_compile_definitions(LC01_localized_messages PRIVATE
  LC01_MODULE_ROOT="${CMAKE_CURRENT_SOURCE_DIR}"
  LC01_RESOURCE_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/resources"
  LC01_SHARED_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/../common/resources"
)
set_target_properties(LC01_localized_messages PROPERTIES
  RUNTIME_OUTPUT_DIRECTORY "${devils_engine_BINARY_DIR}/subprojects/playgrounds/LC01_localized_messages/bin"
)

if (DEVILS_ENGINE_BUILD_TESTS)
  devils_add_test(NAME lyricist_resources_preview COMMAND LC01_localized_messages --verify)
  set_tests_properties(lyricist_resources_preview PROPERTIES LABELS devils_engine)
endif()
