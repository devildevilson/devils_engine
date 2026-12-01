execute_process(
  COMMAND "${PF11}" "--module=${fixture}" "--scene=scenes/${scene}" --inspect
  RESULT_VARIABLE status
  OUTPUT_VARIABLE output
  ERROR_VARIABLE errors
  TIMEOUT 15)

if(scene STREQUAL "demo")
  if(NOT status STREQUAL "0")
    message(FATAL_ERROR "PF11 fixture failed (${status}):\n${output}${errors}")
  endif()
  foreach(expected IN ITEMS
      "model 'models/triangle', clip 1"
      "dependency 'buffers/triangle' from fixture"
      "part 'models/triangle:animations/Move' -> index 0"
      "part 'models/triangle:meshes/Triangle/primitives/0' -> index 0/0"
      "1 skins, 1 declared skin joints"
      "up to 3 vertices and 0 morph weights changed in sampled poses (Ozz)")
    string(FIND "${output}" "${expected}" marker)
    if(marker EQUAL -1)
      message(FATAL_ERROR "Missing PF11 output '${expected}':\n${output}${errors}")
    endif()
  endforeach()
  # Ozz packs translations, so the 1 m fixture allows 1 mm of sampling error.
  string(REGEX MATCH "Max sampled vertex displacement: ([0-9.]+) m" displacement "${output}")
  if(displacement STREQUAL "" OR CMAKE_MATCH_1 LESS 0.999 OR CMAKE_MATCH_1 GREATER 1.001)
    message(FATAL_ERROR "Expected 1 m of vertex motion within 1 mm:\n${output}")
  endif()
elseif(scene STREQUAL "singular")
  string(FIND "${errors}"
    "PF11 glTF 'models/singular': clip 'Flatten', node 0 ('Root'), time 0.25 s: singular or nonfinite normal transform"
    marker)
  if(NOT status STREQUAL "1" OR marker EQUAL -1)
    message(FATAL_ERROR "Expected a named singular pose error, got (${status}):\n${output}${errors}")
  endif()
else()
  message(FATAL_ERROR "Unknown PF11 fixture scene '${scene}'")
endif()
