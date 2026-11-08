# Embeddable DUT-only target. No GoogleTest, testbench or global build flags.
# Consumers set SY_TILELINK_DIR to this repository and include this file.
if(NOT TARGET tilelink_cache)
  get_filename_component(_tl_root "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
  add_library(tilelink_cache STATIC
    "${_tl_root}/src/xbar.cc"
    "${_tl_root}/cache/src/l1cache.cc"
    "${_tl_root}/cache/src/l2cache.cc")
  target_include_directories(tilelink_cache PUBLIC
    "${_tl_root}/include" "${_tl_root}/cache/include")
  target_compile_features(tilelink_cache PUBLIC cxx_std_17)
  target_compile_options(tilelink_cache PRIVATE
    -Wall -Wextra -Wpedantic -Wconversion -UNDEBUG)
endif()
