add_library(devils_lyricist
  src/lyricist/catalog.cpp
  src/lyricist/catalog_tavl.cpp
)
target_include_directories(devils_lyricist PUBLIC "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>")
target_link_libraries(devils_lyricist PUBLIC devils_engine::options PRIVATE devils_engine::utils tavl)
add_library(devils_engine::lyricist ALIAS devils_lyricist)

add_library(devils_lyricist_lua src/lyricist/lua_catalog.cpp)
target_link_libraries(devils_lyricist_lua PUBLIC devils_engine::lyricist devils_engine::bindings_base
  PRIVATE devils_engine::utils)
add_library(devils_engine::lyricist_lua ALIAS devils_lyricist_lua)

add_library(devils_lyricist_resources src/lyricist/catalog_resources.cpp)
target_link_libraries(devils_lyricist_resources PUBLIC devils_engine::lyricist
  PRIVATE devils_engine::demiurg devils_engine::utils)
add_library(devils_engine::lyricist_resources ALIAS devils_lyricist_resources)
