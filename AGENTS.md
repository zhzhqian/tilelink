# AGENTS.md

This file provides guidance to the AI agent when working with code in this repository.

本仓库的完整开发约定（构建/测试/门禁命令、tick 契约、端口协议、波形落盘、基线数字等）维护在 CLAUDE.md 中，工作时务必阅读：

@CLAUDE.md

## 提交约定

- Commit message 使用「类型前缀 + 中文描述」，如 `docs:`、`fix:`、`feat:`、`docs+tb:`（参考 `git log`）。

## 最易踩的坑（详见 CLAUDE.md）

- 跑测试用 `cmake --build build --target check`，不要直接 `ctest`（新增测试文件时 ctest 可能假绿）。
- 改动完成后必须通过 sanitizer 门禁：`build-asan` + `ctest --output-on-failure`。
- 静态检查：`cmake -S . -B build-tidy -DTL_TIDY=ON && cmake --build build-tidy -j`（只挂本项目 target，不扫 googletest）。
