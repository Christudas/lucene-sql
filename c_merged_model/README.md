## What this is

This is a **minimal C program** that supports:

- **Merge**: loads 3 GGUF models (via `llama.cpp`) on a background thread and writes a single `merged_model.json` manifest.
- **Query**: runs the prompt against all 3 models, then uses a chosen **synthesizer model** to combine their answers into one final answer.

This is an **ensemble merge**, not a tensor/weight merge (GGUF models generally can’t be weight-merged safely across different architectures/tokenizers).

## Requirements

- A local checkout of **llama.cpp** (built via CMake)
- CMake 3.16+
- A C compiler
  - Windows: Visual Studio (MSVC) recommended
  - Linux/macOS: gcc/clang

## Build (Windows)

1. Get llama.cpp somewhere, e.g. `C:\src\llama.cpp`
2. Configure & build:

```bat
cd c_merged_model
cmake -S . -B build -DLLAMA_CPP_DIR=C:\src\llama.cpp
cmake --build build --config Release
```

Binary will be at:
- `c_merged_model\build\Release\merged_cli.exe` (MSVC multi-config)

## Build (Linux/macOS)

```sh
cd c_merged_model
cmake -S . -B build -DLLAMA_CPP_DIR=/path/to/llama.cpp -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
```

Binary:
- `c_merged_model/build/merged_cli`

## Run

Run the program and choose:

- `1` to **merge** (writes `merged_model.json`)
- `2` to **query** (reads `merged_model.json` and answers)

