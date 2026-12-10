# Contributing to AXON

Thank you for your interest in AXON! We welcome contributions of all kinds —
bug reports, feature requests, documentation improvements, and code.

## How to contribute

### 1. File an issue first

For anything larger than a typo fix, please [open an issue](https://github.com/axon-daw/axon-daw/issues)
and discuss the change with maintainers before writing code. This helps us
align on design and avoid duplicate work.

### 2. Fork and branch

```bash
git clone https://github.com/axon-daw/axon-daw.git
cd axon-daw
git checkout -b feature/your-feature-name
```

### 3. Make your changes

- Follow the existing code style (C++20, clang-format, 4-space indent).
- Keep the audio thread lock-free and allocation-free.
- Add tests for new DSP or engine functionality.
- Update the README if you change user-facing behavior.

### 4. Run the test suite

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DAXON_BUILD_UI=ON
cmake --build build -j $(nproc)
./build/axon_tests
```

All 34 checks must pass.

### 5. Commit and push

```bash
git add .
git commit -m "feat: describe your change"
git push origin feature/your-feature-name
```

Then open a Pull Request against `main`.

## Code style

- C++20, compiled with `-Wall -Wextra -O3`
- 4-space indentation, braces on the same line
- `snake_case` for variables/functions, `PascalCase` for types
- `kConstant` naming for compile-time constants
- No JUCE, no Qt, no RtAudio/PortAudio in the audio path

## License

By contributing, you agree that your contributions will be licensed under the
Apache License 2.0 (see [LICENSE](LICENSE)).
