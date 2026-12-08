cmake_minimum_required(VERSION 3.30)

project(
  devils_utils
  VERSION 0.1.1
  LANGUAGES CXX C
)

# Компрессия движка — zstd, системный (пакетный менеджер; vcpkg на Windows). Ветка libzstd_static —
# на случай, если zstd всё же соберёт кто-то из зависимостей: тогда в бинарнике остаётся один zstd.
if (TARGET libzstd_static)
  set(ZSTD_TARGET libzstd_static)
else()
  find_package(zstd CONFIG QUIET)
  if (TARGET zstd::libzstd)
    set(ZSTD_TARGET zstd::libzstd)
  elseif (TARGET zstd::libzstd_shared)
    set(ZSTD_TARGET zstd::libzstd_shared)
  elseif (TARGET zstd::libzstd_static)
    set(ZSTD_TARGET zstd::libzstd_static)
  elseif (TARGET zstd)
    set(ZSTD_TARGET zstd)
  elseif (TARGET libzstd)
    set(ZSTD_TARGET libzstd)
  else()
    find_library(ZSTD_LIBRARY NAMES zstd REQUIRED)
    find_path(ZSTD_INCLUDE_DIR NAMES zstd.h REQUIRED)
    add_library(zstd_local INTERFACE)
    target_link_libraries(zstd_local INTERFACE ${ZSTD_LIBRARY})
    target_include_directories(zstd_local INTERFACE ${ZSTD_INCLUDE_DIR})
    set(ZSTD_TARGET zstd_local)
  endif()
endif()

set(SRC_LIST
  src/utils/core.cpp
  src/utils/chunk_address.cpp
  src/utils/block_allocator.cpp
  src/utils/stack_allocator.cpp
  src/thread/pool.cpp
  src/thread/byte_ring.cpp
  src/thread/lock.cpp
  src/thread/stack_pool.cpp
  src/thread/atomic_pool.cpp
  src/utils/deterministic_math.cpp
  src/utils/prng.cpp
  src/utils/process_memory.cpp
  src/utils/atomic_file.cpp
  src/utils/fileio.cpp
  src/utils/root.cpp
  src/utils/time.cpp
  src/utils/timeline.cpp
  src/utils/string_id.cpp
  src/utils/safe_handle.cpp
  #src/utils/sha256.c
  src/utils/sha256cpp.cpp
  src/utf/utf.cpp
  src/utils/compression.cpp
  src/utils/serialization_sink.cpp
  src/utils/loader.cpp
  src/utils/locale.cpp
  #src/utils/patterns.cpp
)

set(HDR_LIST
  include/devils_engine/utils/block_allocator.h
  include/devils_engine/utils/stack_allocator.h
  include/devils_engine/utils/memory_pool.h
  include/devils_engine/thread/pool.h
  include/devils_engine/thread/atomic.h
  include/devils_engine/thread/lock.h
  include/devils_engine/thread/stack_pool.h
  include/devils_engine/thread/atomic_pool.h
  include/devils_engine/thread/queue1.h
  include/devils_engine/thread/spsc_queue.h
  include/devils_engine/utils/type_traits.h
  include/devils_engine/utils/core.h
  include/devils_engine/utils/error.h
  include/devils_engine/utils/log.h
  include/devils_engine/utils/numeric.h
  include/devils_engine/utils/print.h
  include/devils_engine/utils/trace.h
  include/devils_engine/utils/unicode.h
  include/devils_engine/utils/platform.h
  include/devils_engine/utils/crc32c.h
  include/devils_engine/utils/string-utils.hpp
  include/devils_engine/utils/safe_handle.h
  include/devils_engine/utils/prng.h
  include/devils_engine/utils/process_memory.h
  include/devils_engine/utils/dice.h
  include/devils_engine/utils/deterministic_math.h
  include/devils_engine/utils/deterministic_sort.h

  include/devils_engine/utils/serialization.h
  include/devils_engine/utils/serial_glm.h
  include/devils_engine/utils/state_schema.h
  include/devils_engine/utils/atomic_file.h
  include/devils_engine/utils/fileio.h
  include/devils_engine/utils/time-utils.hpp
  include/devils_engine/utils/simulation_time.h
  include/devils_engine/utils/timeline.h
  include/devils_engine/utils/sha256.h
  include/devils_engine/utils/hmac.h
  include/devils_engine/utf/utf.hpp
  include/devils_engine/utils/compression.h
  include/devils_engine/utils/serialization_sink.h
  include/devils_engine/utils/load_stage.h
  include/devils_engine/utils/loader.h
  include/devils_engine/utils/locale-utils.hpp
  include/devils_engine/utils/event_dispatcher.h
  include/devils_engine/utils/event_consumer.h
  include/devils_engine/utils/shared.h
  include/devils_engine/utils/world_surface.h
  include/devils_engine/utils/chunk_address.h
  include/devils_engine/utils/kd_tree.h
 "include/devils_engine/utils/string_id.h")

# mess, why do I made this?
add_library(devils_utils ${SRC_LIST} ${HDR_LIST})

add_library(engine_c_part1 src/utils/sha256.c include/devils_engine/utils/sha256cpp.h)
target_compile_features(engine_c_part1 PRIVATE c_std_11)
target_compile_options(engine_c_part1 PRIVATE
  $<$<CONFIG:DEBUG>:$<$<C_COMPILER_ID:MSVC>:${DEVILS_ENGINE_ARCH_FLAGS_MSVC} /Wall /wd5045 /wd4820 /Zc:preprocessor>>
  $<$<CONFIG:DEBUG>:$<$<C_COMPILER_ID:GNU,Clang>:${DEVILS_ENGINE_ARCH_FLAGS_GNU} -g -Wall -Wextra>>
)
target_compile_options(engine_c_part1 PRIVATE
  $<$<CONFIG:RELEASE>:$<$<C_COMPILER_ID:MSVC>:${DEVILS_ENGINE_ARCH_FLAGS_MSVC} /Wall /O2 /Zc:preprocessor>>
  $<$<CONFIG:RELEASE>:$<$<C_COMPILER_ID:GNU,Clang>:${DEVILS_ENGINE_ARCH_FLAGS_GNU} -O3 -Wall -Wextra>>
)

target_link_libraries(devils_utils
  # glm: the public header utils/shared.h uses glm types. Without the target its consumers found
  # glm only when the system happened to have it installed.
  PUBLIC atomic_queue::atomic_queue Threads::Threads spdlog::spdlog gtl glm::glm #ReflexLibStatic #alpaca::alpaca
  PRIVATE engine_c_part1 ${ZSTD_TARGET} devils_engine::options cpuinfo
)

if (WIN32)
  # psapi — ради `GetProcessMemoryInfo` в process_memory.cpp: пик памяти каждая система отдаёт своим
  # способом, и на Windows он живёт именно там.
  target_link_libraries(devils_utils PRIVATE bcrypt ncrypt crypt32 psapi)
endif()

target_include_directories(devils_utils PUBLIC "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include/>")
target_include_directories(devils_utils PRIVATE "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include/devils_engine/utils>" "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include/devils_engine/utf>" "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include/devils_engine/thread>")
target_include_directories(engine_c_part1 PRIVATE "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include/devils_engine/utils>")

if (MINGW AND CMAKE_CXX_COMPILER_ID STREQUAL GNU)
  target_link_libraries(devils_utils PUBLIC stdc++exp) # std:: print, println, ...
endif()

# Проверка набора инструкций до первого кода под DEVILS_ENGINE_ARCH (src/utils/isa_guard.h). Отдельная
# библиотека без devils_engine::options: сама проверка собрана без флагов архитектуры, а isa_required.cpp
# получает их, чтобы компилятор назвал требуемый набор своими макросами. Якорь тянет объект в каждый
# исполняемый файл: из статической библиотеки иначе не взялся бы никто, ведь вызывать его некому.
add_library(devils_isa_guard STATIC src/utils/isa_guard.cpp src/utils/isa_required.cpp src/utils/isa_guard.h)
target_compile_features(devils_isa_guard PRIVATE cxx_std_20)
target_compile_options(devils_isa_guard PRIVATE $<$<CXX_COMPILER_ID:GNU,Clang>:-Wall -Wextra -Wpedantic> $<$<CXX_COMPILER_ID:MSVC>:/W4>)
set_source_files_properties(src/utils/isa_required.cpp PROPERTIES COMPILE_OPTIONS
  "$<$<CXX_COMPILER_ID:MSVC>:${DEVILS_ENGINE_ARCH_FLAGS_MSVC}>;$<$<CXX_COMPILER_ID:GNU,Clang>:${DEVILS_ENGINE_ARCH_FLAGS_GNU}>")
target_link_libraries(devils_isa_guard PRIVATE cpuinfo)
if (MSVC)
  target_link_libraries(devils_isa_guard PRIVATE user32) # MessageBoxA: у игры без консоли stderr не видно
  target_link_options(devils_isa_guard INTERFACE "/INCLUDE:devils_isa_guard_anchor")
else()
  target_link_options(devils_isa_guard INTERFACE "LINKER:--undefined=devils_isa_guard_anchor")
endif()
target_link_libraries(devils_utils PUBLIC devils_isa_guard)

add_library(devils_engine::utils ALIAS devils_utils)
add_library(devils_engine::thread ALIAS devils_utils)
