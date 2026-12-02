execute_process(COMMAND "${pf12}" "--pack=${module}"
  RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE errors TIMEOUT 20)
if(NOT status STREQUAL "0" OR NOT output MATCHES "Verified exact RGBA8 pixels and exact UASTC blocks after Zstd")
  message(FATAL_ERROR "PF12 packing and verification failed (${status}):\n${output}${errors}")
endif()

foreach(variant IN ITEMS rgba8 rgba8_zstd uastc uastc_zstd)
  if(NOT EXISTS "${module}/textures/${variant}.ktx2" OR NOT output MATCHES "textures/${variant} 128x96")
    message(FATAL_ERROR "PF12 did not write and load '${variant}':\n${output}")
  endif()
endforeach()

execute_process(COMMAND "${pf12}" "--module=${module}" --texture=/textures/uastc_zstd
  RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE errors TIMEOUT 5)
if(NOT status STREQUAL "0" OR NOT output MATCHES "textures/uastc_zstd 128x96 UASTC Zstd")
  message(FATAL_ERROR "PF12 independent load failed (${status}):\n${output}${errors}")
endif()

file(WRITE "${module}/textures/truncated.ktx2" "not a complete KTX2 file")
execute_process(COMMAND "${pf12}" "--module=${module}" --texture=/textures/truncated
  RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE errors TIMEOUT 5)
if(NOT status STREQUAL "1" OR NOT errors MATCHES "textures/truncated.*read KTX2 header failed")
  message(FATAL_ERROR "PF12 failed to reject a short container (${status}):\n${output}${errors}")
endif()
