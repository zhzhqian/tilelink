cmake_minimum_required(VERSION 3.20)
project(tilelink_tlul CXX)

# 下限是 3.20 而非 3.14：GTest::gtest / GTest::gtest_main 这两个 imported target
# 由 FindGTest 在 3.20 才引入（3.14-3.19 只提供已废弃的 GTest::GTest / GTest::Main），
# 且 gtest_discover_tests 的 DISCOVERY_MODE PRE_TEST 需要 3.18。若声称支持 3.14，
# 在老版本上 find_package(GTest) 会成功、从而绕过下面的 FetchContent 回退，
# 然后在 generate 阶段报 "target GTest::gtest not found" —— 是个静默陷阱。

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# 导出 compile_commands.json，供 clangd / IDE 解析 include 路径。
# 不导出的话编辑器会把 #include "tl/types.h" 报成找不到文件——纯假报，但很扰人。
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# 本项目只面向 GCC / Clang。
# -Wconversion 在这里格外值钱：mask_t 是 uint8_t、size 是 log2 值、地址是 64 位，
# 隐式窄化很容易悄悄吃掉高位 lane。现在开着是零成本，等 tb/ 与 test/ 铺开再开
# 就变成一次清理工程了。
set(TL_WARNINGS -Wall -Wextra -Wpedantic -Wconversion)

# 默认 Debug：本项目的全部价值在于定位 cycle-accurate 的协议违规，
# 没有 -g 的话失败断言无法直接进 gdb。
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()

# ---- assert 必须始终有效 ----
#
# 本项目的验证策略高度依赖 assert()：active_mask 的四条前提、端口未 bind 的
# 检查、monitor 的周期单调性、slave 与 scoreboard 的范围检查——它们的作用是把
# **静默假绿**变成**响亮崩溃**，不是可有可无的调试辅助。
#
# NDEBUG 会把它们全部编译掉，后果不止是"少了些检查"：
#   * assert 内部的表达式不再参与编译，藏在里面的编译错误会静默消失
#     （实际发生过：slave.cc 的一条范围 assert 引用了不存在的变量，
#      RelWithDebInfo 下毫无提示，切回 Debug 才暴露）
#   * 4 个死亡测试（#ifndef NDEBUG 保护）整体消失，测试数从 210 掉到 206
#
# 因此无论 CMAKE_BUILD_TYPE 是什么，都把 -DNDEBUG 去掉。要跑真正的 Release
# （关掉 assert 换性能）时显式加 -DTL_ALLOW_NDEBUG=ON。
option(TL_ALLOW_NDEBUG "允许 NDEBUG 生效（会关掉全部 assert 与死亡测试）" OFF)
if(NOT TL_ALLOW_NDEBUG)
  foreach(_cfg RELEASE RELWITHDEBINFO MINSIZEREL)
    string(REPLACE "-DNDEBUG" "" CMAKE_CXX_FLAGS_${_cfg} "${CMAKE_CXX_FLAGS_${_cfg}}")
  endforeach()
  if(CMAKE_BUILD_TYPE AND NOT CMAKE_BUILD_TYPE STREQUAL "Debug")
    message(STATUS
      "TileLink: CMAKE_BUILD_TYPE=${CMAKE_BUILD_TYPE}，已移除 -DNDEBUG 以保留 assert。"
      " 如需关闭请配置 -DTL_ALLOW_NDEBUG=ON")
  endif()
endif()

# 端口层持有互指的裸指针（InPort/OutPort），ASan/UBSan 值得随手可开。
option(TL_SANITIZE "Build with AddressSanitizer + UndefinedBehaviorSanitizer" OFF)
if(TL_SANITIZE)
  list(APPEND TL_WARNINGS -fsanitize=address,undefined -fno-omit-frame-pointer)
  add_link_options(-fsanitize=address,undefined)
endif()

# 静态检查默认关闭（全量跑一遍明显拖慢构建），需要时 -DTL_TIDY=ON。
option(TL_TIDY "构建时对本项目 target 跑 clang-tidy（配置见 .clang-tidy）" OFF)
if(TL_TIDY)
  find_program(TL_CLANG_TIDY_EXE NAMES clang-tidy REQUIRED)
endif()

# GoogleTest：优先系统包，回退到 FetchContent（需要网络）
find_package(GTest QUIET)
if(NOT GTest_FOUND)
  include(FetchContent)
  # 只要 gtest：不建 gmock、不生成安装规则
  set(BUILD_GMOCK   OFF CACHE BOOL "" FORCE)
  set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
  FetchContent_Declare(googletest
    URL https://github.com/google/googletest/archive/refs/tags/v1.14.0.zip)
  FetchContent_MakeAvailable(googletest)
  set(TL_GTEST      gtest)
  set(TL_GTEST_MAIN gtest_main)
else()
  set(TL_GTEST      GTest::gtest)
  set(TL_GTEST_MAIN GTest::gtest_main)
endif()

enable_testing()

# 警告只加在自己的 target 上。不用 add_compile_options：目录级选项会追加到
# googletest 自身的 -Wno-* 之后，把上游刻意关掉的警告重新打开。
function(tl_private_warnings target)
  get_target_property(type ${target} TYPE)
  if(NOT type STREQUAL "INTERFACE_LIBRARY")
    target_compile_options(${target} PRIVATE ${TL_WARNINGS})
  endif()
endfunction()

# clang-tidy 同理只挂本项目 target：googletest 源码过不了我们的 bugprone-* 族，
# 扫它只会得到上千条无法处置的噪音。
function(tl_private_tidy target)
  if(TL_TIDY)
    get_target_property(type ${target} TYPE)
    if(NOT type STREQUAL "INTERFACE_LIBRARY")
      set_target_properties(${target} PROPERTIES CXX_CLANG_TIDY "${TL_CLANG_TIDY_EXE}")
    endif()
  endif()
endfunction()

# DUT：开发者实现体。Task 8 之前 src/ 为空，故用 GLOB 容忍缺失。
file(GLOB TL_DUT_SRCS CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/*.cc)
if(TL_DUT_SRCS)
  add_library(tl ${TL_DUT_SRCS})
  target_include_directories(tl PUBLIC include)
else()
  add_library(tl INTERFACE)
  target_include_directories(tl INTERFACE include)
endif()
tl_private_warnings(tl)
tl_private_tidy(tl)

# testbench 验证组件
file(GLOB TL_TB_SRCS CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/tb/*.cc)
if(TL_TB_SRCS)
  add_library(tltb ${TL_TB_SRCS})
  target_include_directories(tltb PUBLIC include tb)
  target_link_libraries(tltb PUBLIC tl ${TL_GTEST})
  # 波形落盘目录。用编译期注入而非相对路径：cwd 随调用方式漂移（ctest 在 build/，
  # 而 ./build/tl_tests 在仓库根，后者会拉出一个未被 .gitignore 覆盖的 wave/）。
  # 注入还顺带让 build/ 与 build-asan/ 的波形自动分开——否则后跑的覆盖前面的，
  # 而 sanitizer 下的失败恰恰最值得留波形。TL_WAVE_DIR 可覆盖。
  target_compile_definitions(tltb PRIVATE
    TL_WAVE_DIR_DEFAULT="${CMAKE_BINARY_DIR}/wave")
else()
  add_library(tltb INTERFACE)
  target_include_directories(tltb INTERFACE include tb)
  target_link_libraries(tltb INTERFACE tl ${TL_GTEST})
endif()
tl_private_warnings(tltb)
tl_private_tidy(tltb)

file(GLOB TL_TEST_SRCS CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/test/*.cc)
add_executable(tl_tests ${TL_TEST_SRCS})
target_link_libraries(tl_tests PRIVATE tltb ${TL_GTEST_MAIN})
tl_private_warnings(tl_tests)
tl_private_tidy(tl_tests)

include(GoogleTest)
# POST_BUILD 模式下发现超时会把刚链接好的二进制删掉，变成一次没有可调试产物的
# build 失败；PRE_TEST 把发现推迟到 ctest 阶段。默认 5s 对静态初始化较重的
# 参数化测试也偏紧。
gtest_discover_tests(tl_tests
  DISCOVERY_MODE    PRE_TEST
  DISCOVERY_TIMEOUT 60)

# 两级 cache 子项目（2026-08-22 起）。必须在 gtest_discover_tests 可用之后
# （它 include(GoogleTest)）、且在 tl / tltb 两个 target 定义之后 —— 子项目链接它们。
add_subdirectory(cache)

# ctest 只读已生成的测试清单：新增 test/*.cc 后若不先 build，会在旧清单上报绿
# 并返回 0。check 目标把"构建"和"跑测试"绑在一起，避免这个假绿。
#
# DEPENDS 里必须列出**全部**测试二进制。少列一个的后果不是链接错误而是假绿：
# ctest 会拿上一次构建出来的旧二进制跑（或者干脆跳过那些用例）。
# cache_tb_tests / cache_l2_tests / cache_tests 是条件生成的
# （见 cache/CMakeLists.txt），所以用 if(TARGET) 收集。
set(TL_CHECK_DEPS tl_tests)
foreach(t cache_tb_tests cache_l2_tests cache_tests)
  if(TARGET ${t})
    list(APPEND TL_CHECK_DEPS ${t})
  endif()
endforeach()
add_custom_target(check
  COMMAND ${CMAKE_CTEST_COMMAND} --output-on-failure
  DEPENDS ${TL_CHECK_DEPS}
  WORKING_DIRECTORY ${CMAKE_BINARY_DIR})
