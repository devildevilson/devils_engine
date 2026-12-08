cmake_minimum_required(VERSION 3.30)

project(
  devils_kinesis
  VERSION 0.1.0
  LANGUAGES CXX
)

add_library(devils_kinesis
  src/kinesis/runtime.cpp
  src/kinesis/jobs.cpp
  src/kinesis/world.cpp
  src/kinesis/character.cpp
  src/kinesis/prototype_doll.cpp
  src/kinesis/bodies.cpp
  src/kinesis/jolt_minimal.cpp
  include/devils_engine/kinesis/jolt_minimal.h
  include/devils_engine/kinesis/runtime.h
  include/devils_engine/kinesis/jobs.h
  include/devils_engine/kinesis/world.h
  include/devils_engine/kinesis/character.h
  include/devils_engine/kinesis/prototype_doll.h
  include/devils_engine/kinesis/bodies.h
  include/devils_engine/kinesis/jolt/convert.h
  include/devils_engine/kinesis/jolt/shared_jobs.h
)

target_include_directories(devils_kinesis
  PUBLIC "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include/>"
)

# utils PUBLIC: адрес чанка (utils/chunk_address.h); glm — граница kinesis (векторы, повороты).
# Jolt PRIVATE: публичные заголовки kinesis без Jolt (jolt_minimal.h). Потребитель, который
# работает с Jolt напрямую или берёт переходы из kinesis/jolt/, линкует Jolt::Jolt сам — так
# у его единиц трансляции те же определения Jolt (CROSS_PLATFORM_DETERMINISTIC и прочие).
target_link_libraries(devils_kinesis
  PUBLIC devils_engine::utils glm::glm
  PRIVATE Jolt::Jolt devils_engine::options
)

# Публичные заголовки собираются без путей Jolt: заголовок, подключивший Jolt, ломает эту цель.
add_library(devils_kinesis_headers_without_jolt OBJECT src/check/headers_without_jolt.cpp)
target_link_libraries(devils_kinesis_headers_without_jolt PRIVATE devils_kinesis devils_engine::options)

add_library(devils_engine::kinesis ALIAS devils_kinesis)
