# Whale

Whale is an independent, open-source engine for building real-time 3D games and interactive experiences. It brings key parts of engine development into one workflow, including runtime systems, rendering, content pipelines, and development tools.

Whale takes inspiration from established engines, while building its own architecture and APIs. It isn't a drop-in replacement for those engines or a claim of feature parity.

## At a glance

- **Engine foundation:** Modular C++23 code with a Vulkan-based rendering backend.
- **Runtime systems:** Building blocks for scenes, gameplay, input, physics, animation, and audio.
- **Content workflow:** Asset import and cooking, plus runtime and editor tools.
- **Development tools:** Samples, tests, and an editor to support your workflow.
- **Desktop platforms:** CMake presets for Windows, Linux, and macOS. Platform and hardware support is still evolving.

## Project status

Whale is actively developed, so its APIs, features, and platform support may change. Not every system is production-ready. This page gives a high-level overview; check the documentation and source code for current behavior and limitations.

## Build and test

See the [getting started guide](docs/guides/getting-started.md) for prerequisites. To build and test on Windows x64, run:

```sh
cmake --preset windows-x64
cmake --build --preset windows-x64 --parallel
ctest --preset windows-x64 --output-on-failure
```

Other presets include `linux-x64`, `macos-universal`, and ARM64 configurations. See [testing and CI](docs/testing.md) for test modes and platform details.

## Documentation

- [Getting started](docs/guides/getting-started.md)
- [Create your first scene](docs/guides/first-scene.md)
- [Project layout](docs/guides/project-layout.md)
- [Architecture](docs/architecture.md)
- [Conventions](docs/conventions.md)
- [Known gaps and limitations](docs/known-gaps.md)
- [Documentation directory](docs/)
- [Contributing](.github/CONTRIBUTING.md)
- [Code of Conduct](.github/CODE_OF_CONDUCT.md)
- [Security Policy](.github/SECURITY.md)

## License

Whale is **source-available**, not open source. It is licensed under the
[Whale Source-Available License v1.0 (WSAL-1.0)](LICENSE) — a custom,
custom license that is deliberately stricter on USE (express engine
non-compete, hosted-service ban, ML-training ban, rename/attribution duties,
audit rights, no patent grant) but **never charges a fee on revenue**: no
royalty, no revenue share, no runtime or seat fee, no revenue threshold, free
at any scale. Paid support and hosted services are optional, not required to
ship.

Third-party components keep their own licenses; see `THIRD_PARTY_NOTICES.txt`.
Whale is not Apache-2.0, MIT, GPL, or any OSI-approved license.