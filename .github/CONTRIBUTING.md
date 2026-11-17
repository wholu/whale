# Contributing to Whale

Thanks for helping improve Whale. Contributions can include engine code,
rendering and tools, tests, documentation, and reproducible bug reports.

Before starting a large change, open an issue to discuss its scope and design.
For smaller changes, check existing issues and pull requests so work is not
duplicated.

## Project conventions

- Whale is a C++23 project built with CMake presets. Follow the patterns and
  public API boundaries of the module you are changing.
- Keep changes focused. Explain behavior changes, compatibility implications,
  and important tradeoffs in the pull request.
- Add or update tests for behavior changes. Unit tests live under
  `tests/unit/<module>` and are listed explicitly in `tests/CMakeLists.txt`.
- Prefer deterministic tests. GPU-dependent checks may require Vulkan and can
  be unavailable on some developer machines; state clearly which checks were
  skipped.
- Update relevant documentation when changing user-facing behavior, build
  options, file formats, or workflows.
- Include only code and assets that you have permission to contribute. Do not
  commit credentials, private data, build products, captures, or temporary logs.
- Follow the [Code of Conduct](CODE_OF_CONDUCT.md). Report suspected
  vulnerabilities privately using [the Security Policy](SECURITY.md).

## Build and test

Install the prerequisites for your platform, then configure, build, and run the
tests with its CMake preset. For Windows x64:

```sh
cmake --preset windows-x64
cmake --build --preset windows-x64 --parallel
ctest --preset windows-x64 --output-on-failure
```

Use `linux-x64` or `macos-universal` in place of `windows-x64` on those
platforms. The presets and prerequisites are described in the root
[README](../README.md). CTest runs correctness checks by default; timing
budgets are opt-in through `WHALE_PERF_TESTS`.

For changes under `tools/rs/asset-audit`, run these checks from that directory:

```sh
cargo fmt --check
cargo clippy --all-targets --locked -- -D warnings
cargo test --all-targets --locked
```

If `clang-format` is available, check changed C++ files with:

```sh
clang-format --dry-run --Werror path/to/changed_file.cpp
```

In the pull request, list the commands you actually ran and their results.
Mention any platform, GPU, or test coverage you could not verify.

## Pull requests

Use the [pull request template](pull_request_template.md). Keep each pull
request reviewable, link related issues, and describe any user-visible or
asset-format changes. Do not claim a check passed unless it was run or reported
successfully by CI.
