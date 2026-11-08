# 两级 cache 子项目（spec: docs/superpowers/specs/2026-08-22-cache-hierarchy-design.md）
#
# 与根项目的关系：链接既有的 tl（协议层 DUT）与 tltb（monitor / scoreboard /
# coh_checker / stub / wave_log）两个 target，`include/tl` 与 `src/` 一行都不改（决定 D6）。
#
# ---- 为什么是两个测试二进制 ----
# 绿组（参考模型、checker 负向自检、stub 自测）**不依赖 cache DUT**，红组依赖。
# 如果只有一个二进制，`cache/src/` 为空时链接就失败，连绿组都跑不了 —— 而绿组恰恰是
# 红组的判据来源，必须能先独立验收（plan part1 的「一个必须先解决的构建问题」）。
#
#   cache_tb_tests  绿组，只链接 tb，src/ 空也能跑
#   cache_tests     全量，链接 cache_dut；src/ 为空时**不生成**这个目标
#
# 用两个 GLOB 而不是一个：自检与 DUT 用例天然分离（当前 40 / 127 条），
# 不需要 `ctest -R` 的正则去猜哪条属于哪组 —— 那种判据在新增用例时会静默失效
# （CLAUDE.md 记着 xbar 轮与 TL-C 轮的 grep 判据都过期了）。

# ---- cache DUT（开发者实现体）----
file(GLOB CACHE_DUT_SRCS CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/*.cc)
if(CACHE_DUT_SRCS)
  add_library(cache_dut ${CACHE_DUT_SRCS})
  target_include_directories(cache_dut PUBLIC include)
  target_link_libraries(cache_dut PUBLIC tl)
else()
  add_library(cache_dut INTERFACE)
  target_include_directories(cache_dut INTERFACE include)
  target_link_libraries(cache_dut INTERFACE tl)
endif()
tl_private_warnings(cache_dut)
tl_private_tidy(cache_dut)

# ---- cache testbench（设计方交付）----
file(GLOB CACHE_TB_SRCS CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/tb/*.cc)
if(CACHE_TB_SRCS)
  add_library(cache_tb ${CACHE_TB_SRCS})
  target_include_directories(cache_tb PUBLIC include tb)
  target_link_libraries(cache_tb PUBLIC cache_dut tltb ${TL_GTEST})
else()
  add_library(cache_tb INTERFACE)
  target_include_directories(cache_tb INTERFACE include tb)
  target_link_libraries(cache_tb INTERFACE cache_dut tltb ${TL_GTEST})
endif()
tl_private_warnings(cache_tb)
tl_private_tidy(cache_tb)

# ---- 绿组：不依赖 DUT ----
# 文件名前缀 test_tb_ 是硬约定：它决定一条用例进哪个二进制，而"进错二进制"的现象是
# 链接错误（src/ 空时）或红组被误判成绿组，两者都不明显。
file(GLOB CACHE_TB_TEST_SRCS CONFIGURE_DEPENDS
     ${CMAKE_CURRENT_SOURCE_DIR}/test/test_tb_*.cc)
if(CACHE_TB_TEST_SRCS)
  add_executable(cache_tb_tests ${CACHE_TB_TEST_SRCS})
  target_link_libraries(cache_tb_tests PRIVATE cache_tb ${TL_GTEST_MAIN})
  tl_private_warnings(cache_tb_tests)
  tl_private_tidy(cache_tb_tests)
  gtest_discover_tests(cache_tb_tests
    DISCOVERY_MODE    PRE_TEST
    DISCOVERY_TIMEOUT 60)
endif()

# ---- 红组：按已落地的 DUT 分层生成 ----
# R1 的完整用例依赖 L1 + L2；但 L2 可以先由 RealL2StubTb 独立验收。
# 不能用“src/ 里任意一个 .cc 存在”代表两个 DUT 都完成：只实现 L2 时那会生成
# 全量 cache_tests，最终在链接阶段报一大片 L1Cache undefined reference。
file(GLOB CACHE_L1_DUT_SRCS CONFIGURE_DEPENDS
     ${CMAKE_CURRENT_SOURCE_DIR}/src/*l1*.cc)
file(GLOB CACHE_L2_DUT_SRCS CONFIGURE_DEPENDS
     ${CMAKE_CURRENT_SOURCE_DIR}/src/*l2*.cc)
file(GLOB CACHE_DUT_TEST_SRCS CONFIGURE_DEPENDS
     ${CMAKE_CURRENT_SOURCE_DIR}/test/test_cache_*.cc)

# L2-only：stub L1 + 真 L2 + stub DRAM，不需要 L1Cache 实现。
set(CACHE_L2_TEST_SRC
    ${CMAKE_CURRENT_SOURCE_DIR}/test/test_cache_backpressure.cc)
if(CACHE_L2_DUT_SRCS AND NOT CACHE_L1_DUT_SRCS AND EXISTS ${CACHE_L2_TEST_SRC})
  add_executable(cache_l2_tests ${CACHE_L2_TEST_SRC})
  target_link_libraries(cache_l2_tests PRIVATE cache_tb ${TL_GTEST_MAIN})
  tl_private_warnings(cache_l2_tests)
  tl_private_tidy(cache_l2_tests)
  gtest_discover_tests(cache_l2_tests
    TEST_PREFIX       "L2Only."
    DISCOVERY_MODE    PRE_TEST
    DISCOVERY_TIMEOUT 60)
endif()

if(CACHE_DUT_TEST_SRCS AND CACHE_L1_DUT_SRCS AND CACHE_L2_DUT_SRCS)
  add_executable(cache_tests ${CACHE_DUT_TEST_SRCS})
  target_link_libraries(cache_tests PRIVATE cache_tb ${TL_GTEST_MAIN})
  tl_private_warnings(cache_tests)
  tl_private_tidy(cache_tests)
  gtest_discover_tests(cache_tests
    DISCOVERY_MODE    PRE_TEST
    DISCOVERY_TIMEOUT 60)
elseif(CACHE_DUT_TEST_SRCS)
  message(STATUS
    "cache: L1/L2 尚未全部实现，跳过完整 cache_tests；"
    "使用 cache_red_compile 做红组编译检查，已实现 L2 时另跑 cache_l2_tests")

  # 只编译、不链接：在两个 DUT 都落地之前，仍对全部红组源文件做类型检查。
  add_library(cache_red_compile OBJECT ${CACHE_DUT_TEST_SRCS})
  target_link_libraries(cache_red_compile PRIVATE cache_tb ${TL_GTEST})
  tl_private_warnings(cache_red_compile)
  tl_private_tidy(cache_red_compile)
endif()
