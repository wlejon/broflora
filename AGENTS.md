# AGENTS.md

## Role & Boundaries

`broflora` is a C++20 static library implementing the multi-scale plant ecosystem simulation from Makowski et al. 2019 (*Synthetic Silviculture*), consumed standalone or via `add_subdirectory` (e.g. by `bro`). It is a stateful simulation: geometry is emitted at the boundary into `bromesh` types (`mesh_emit.h`, `clumps.h`, `tubes.h`, `sway.h`, `leaf_cluster.h`, `sdf_mesh.h`).

- `broflora_api` (`src/api/`, public entry `include/broflora/api/api.h`) owns the Bronze JS binding (`bro.flora`), AOT-compiling `src/api/js/flora.js` via the `bronze` CLI (`BRONZE_BUILD_CLI=ON`) into an object linked into `broflora_api` (or a no-op stub when `BRASS_HOST_BACKEND` is absent).
- Hard sibling dependencies: `bromath`, `bromesh`, and `bronze` (with `brass`). OpenMP is optional (auto-detected).

## Build & Test

Linux / macOS (default generator; avoid `-G Ninja` because `bromesh`'s `osqp`/`QDLDL` dependency fails under Ninja):
```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 4
ctest --test-dir build --output-on-failure
```

Windows (MSVC):
```powershell
cmake -S . -B build
cmake --build build --config Release --parallel 4
ctest --test-dir build -C Release --output-on-failure
```

- Tests use the custom `TEST(name) { ... }` harness in `tests/test_framework.h`.
- CTest runs `broflora_test`, `test_sdf_mesh`, `broflora_api_test`, and `broflora_api_test_gcstress` (`BRONZE_GC_STRESS=1`, when `BROFLORA_API_COMPILED_JS` is enabled).
- Non-test tools built alongside tests: `broflora_bench_nursery`, `broflora_preset_report`.

## CMake Targets & Options

**Targets:** `broflora` (`broflora::broflora`), `broflora_api` (`broflora::api`), `broflora_grove` (example), `broflora_test`, `test_sdf_mesh`, `broflora_api_test`, `broflora_bench_nursery`, `broflora_preset_report`.

| Option / Mechanism | Default | Notes |
|---|---|---|
| `BROFLORA_TESTS` | `${PROJECT_IS_TOP_LEVEL}` | Build test suite and bench/report tools (top-level only). |
| `BROFLORA_EXAMPLES` | `${PROJECT_IS_TOP_LEVEL}` | Build `broflora_grove` example driver (top-level only). |
| `OpenMP` (auto-detected) | Optional | Parallelizes light/vigor/development passes and API emit; serial when absent. |
| `BROFLORA_SIM_HASH` | Generated | Hash of `_sim_sources` (step `.cpp`/`.h`, `src/internal_*.h`, `bromath/*.h`) via `cmake/sim_hash.cmake`, keying `growCached`. |

## Directory Map

| Path | Contents |
|---|---|
| `include/broflora/` (core) | `broflora.h`, `world.h`, `plant.h`, `module.h`, `orientation.h`, `environment.h`, `light.h`, `vigor.h`, `development.h`, `spawning.h`, `senescence.h`, `validate.h`, `prototypes.h`, `presets.h`, `world_io.h` |
| `include/broflora/` (emit) | `bromesh` boundary: `mesh_emit.h`, `clumps.h`, `tubes.h`, `sway.h`, `leaf_cluster.h`, `sdf_mesh.h` |
| `include/broflora/api/api.h` | Public C++ entry (`broflora::api::installFlora()`) for the Bronze JS binding |
| `src/` | Implementation mirroring `include/broflora/` plus `internal_*.h` helpers |
| `src/api/` | `broflora_api` C++ natives (`native_flora*.cpp`), `flora.globals`, and AOT-compiled `js/flora.js` |
| `tests/` | `broflora_test`, `test_sdf_mesh`, `broflora_api_test`, `bench_nursery.cpp`, `preset_report.cpp` |
| `examples/` | `grove.cpp` (`broflora_grove`) |

## Load-Bearing Invariants

- **Step contract:** `step(WorldState&, float dt)` (`stepWithObserver(world, dt, {})`) snaps origins to terrain, builds the spatial hash, runs A through E (`evaluateLightAndCollisions`, `runVigorPasses`, `developModules`, `spawnModules`, `ecosystemTick`), and refreshes climber supports (`refreshSupports`). Update `_sim_sources` in `CMakeLists.txt` whenever adding a file that affects simulation outputs so `BROFLORA_SIM_HASH` stays sound.
- **Builders & topo order:** Modules in `Plant::modules` must remain topologically sorted (parents before children). Use `addPrototype`, `addVoronoiSite`, `addPlant`, and `validate()` rather than raw vector pushes; `removePlant` swap-and-pops (indices are unstable across `removePlant` and `step`).
- **Deterministic OpenMP reductions:** Parallel passes (e.g. `src/light.cpp` spatial-hash overlap blocks) collect per-block results and replay accumulations in deterministic serial walk order so floating-point sums are bit-identical across thread counts. All randomness uses explicit `uint64_t` seeds via `bromath/rng.h` (never global RNG state).
- **Data layouts & vegetation records:** Flat parallel arrays matching `bromesh` (column-major `float[16]` matrices, `xyzw` quaternions, 16-float vegetation sway records per leaf/clump/tube in `sway.h`/`clumps.h`/`tubes.h`). Foliage and segment lists remain index-aligned.
- **Ecosystem rules:** Keep every source file strictly `< 1,000` lines. Edit sibling repos in `../<name>`, never under `build/_deps/`. Dependencies resolve via `cmake/bro_deps.cmake` (siblings track `main`).
