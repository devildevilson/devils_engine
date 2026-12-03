add_executable(PF12_ktx2_textures main.cpp)
find_package(PNG REQUIRED)
target_link_libraries(PF12_ktx2_textures PRIVATE
  devils_engine::playground_cli devils_engine::playground_resources devils_engine::demiurg
  devils_engine::utils ktx PNG::PNG Vulkan::Headers)
set_target_properties(PF12_ktx2_textures PROPERTIES
  RUNTIME_OUTPUT_DIRECTORY "${devils_engine_BINARY_DIR}/subprojects/playgrounds/PF12_ktx2_textures/bin")

if(DEVILS_ENGINE_BUILD_TESTS)
  devils_add_test(NAME PF12_ktx2_roundtrip COMMAND "${CMAKE_COMMAND}"
    "-Dpf12=$<TARGET_FILE:PF12_ktx2_textures>"
    "-Dmodule=${CMAKE_CURRENT_BINARY_DIR}/test_module" -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/roundtrip.cmake")
  set_tests_properties(PF12_ktx2_roundtrip PROPERTIES LABELS devils_engine TIMEOUT 30)
endif()
