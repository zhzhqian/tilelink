# Repository Guidelines

## Project Structure & Module Organization

This repository implements a cycle-accurate C++17 TileLink model. Protocol DUT code lives in `include/tl/` and `src/` (`TlMaster`, `TlSlave`, and `TlXbar`). Verification infrastructure—monitors, scoreboards, stubs, fixtures, and waveform support—lives in `tb/`; GoogleTest cases are in `test/`. The `cache/` subtree is a separate L1/L2 project with matching `include/`, `src/`, `tb/`, and `test/` directories. Protocol references and design records are under `docs/`, with `tilelink_spec_1.8.1.pdf` as the normative source.

Before changing code, read `CLAUDE.md`. It contains the authoritative tick contract, port handshake rules, fixture selection, waveform behavior, current gates, and known pitfalls. Treat `tb/` and `test/` as executable specifications: when an integration test fails, investigate DUT code first rather than weakening the test.

## Build, Test, and Development Commands

```bash
cmake -S . -B build && ln -sf build/compile_commands.json compile_commands.json
cmake --build build -j
cmake --build build --target check
./build/tl_tests --gtest_filter='MonitorTest.*'
cmake -S . -B build-tidy -DTL_TIDY=ON && cmake --build build-tidy -j
cmake -S . -B build-asan -DTL_SANITIZE=ON && cmake --build build-asan -j \
  && (cd build-asan && ctest --output-on-failure)
```

Use the `check` target for normal validation. Do not run bare `ctest` after adding tests: its generated test list may be stale and report a false pass. The sanitizer run is mandatory before completion. If cache DUT sources are incomplete, use `cmake --build build --target cache_red_compile` to type-check red-group tests without linking.

## Coding Style & Naming Conventions

Use two-space indentation, C++17, and existing brace/include style. Types use `PascalCase`; functions and variables use `snake_case`; private data members end in `_`. Test files follow `test_*.cc`; cache green-group tests must use `test_tb_*.cc`, while DUT-dependent tests use `test_cache_*.cc`. Keep assertions active and use port accessors (`fire()`, `has_fired()`, `clear_fire()`) instead of hand-written `valid && ready`. Static analysis is configured by `.clang-tidy`; compiler warnings include `-Wall -Wextra -Wpedantic -Wconversion`.

## Testing & Debugging

Add focused GoogleTest coverage near the affected subsystem and preserve cycle-exact expectations. Failed fixture tests write full histories to `<build-dir>/wave/`; use `TL_WAVE=all`, `off`, or `TL_WAVE_DIR=/tmp/w` as needed. Read failure diagnostics and diff waveform files before adding ad hoc logging.

## Commit & Pull Request Guidelines

Follow recent history: `type: 中文描述` or scoped forms such as `fix(tb): ...`, `feat(c): ...`, and `docs+tb: ...`. Keep commits focused. Pull requests should explain behavior changes, identify affected DUT/spec areas, list normal, sanitizer, and tidy results, and attach relevant failure output or waveform evidence when timing behavior changes.
