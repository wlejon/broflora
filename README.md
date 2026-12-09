# broflora

[![CI](https://github.com/wlejon/broflora/actions/workflows/ci.yml/badge.svg)](https://github.com/wlejon/broflora/actions/workflows/ci.yml)
[![CodeQL](https://github.com/wlejon/broflora/actions/workflows/codeql.yml/badge.svg)](https://github.com/wlejon/broflora/actions/workflows/codeql.yml)
[![License: MIT](https://img.shields.io/badge/License-MIT-blue.svg)](LICENSE)

A C++20 library for **multi-scale plant ecosystem simulation** — simulating branch modules, plants, and ecosystems forward in time and emitting 3D geometry via [bromesh](https://github.com/wlejon/bromesh).

`broflora` is part of the [bro ecosystem](https://github.com/wlejon/bro/blob/main/docs/ecosystem.md), built on [bromath](https://github.com/wlejon/bromath) and [bromesh](https://github.com/wlejon/bromesh). [bro](https://github.com/wlejon/bro) exposes it as `bro.flora` via `src/api/` (`broflora_api`).

The JS binding uses [bronze](https://github.com/wlejon/bronze) and [brass](https://github.com/wlejon/brass). Simulation runs on the CPU (with OpenMP when available) on Windows, Linux, and macOS.

## Quick Start

See [`examples/grove.cpp`](examples/grove.cpp) for a complete runnable program that grows a world and exports Wavefront OBJ:

```cpp
#include "broflora/broflora.h"

using namespace broflora;

WorldState world;
uint32_t fork = addPrototype(world, forkModule());
uint32_t straight = addPrototype(world, straightModule());
addVoronoiSite(world, fork, /*determinacy=*/0.2f, /*apicalControl=*/0.85f);
addVoronoiSite(world, straight, /*determinacy=*/0.8f, /*apicalControl=*/0.40f);

Plant seedling;
seedling.effectiveRootVigorMax = seedling.species.rootVigorMax;
seedling.modules.push_back({.prototype = prototypeAt(world, fork),
                            .vigor = seedling.species.minVigor * 2.0f, .light = 1.0f,
                            .parent = UINT32_MAX});
addPlant(world, std::move(seedling));

for (int i = 0; i < 200; ++i) step(world, 0.1f);
MeshData mesh = emitWorldMesh(world, /*sides=*/6);
```

## Highlights

- **Per-tick ecosystem loop (`step()`)**: spatial-hash (`bromath::SpatialHash3D`) sphere intersection and shadow grids, two-pass Borchert–Honda vigor distribution, pipe-model thickening with tropism/sag/climb, habit-grouped Voronoi prototype spawning, and senescence / climate-driven seeding.
- **Species presets, caching & terrain**: built-in broadleaf/conifer/shrub presets (`presets.h`), binary world serialization & source-hashed `growCached` (`world_io.h`), terrain origin snap / root tilt / slope-gated seeding, module templates (`prototypes.h`), and an optional per-phase `StepObserver`.
- **Direct `bromesh` geometry emit (`mesh_emit.h`, `clumps.h`, `tubes.h`, `sway.h`)**: tapered-cylinder branch meshes, `BranchSegment` skeletons, per-segment `FoliageSample`, `BloomAnchor` points, crown `LeafClump` masses (`clumps.h`), mitered bark `TubeSegment` walls with root flare / branch collar (`tubes.h`), and three-level cantilever wind sway + 16-float vegetation records (`sway.h`).
- **Botanical foliage & SDF meshing**: phyllotactic leaf arrangements (`leaf_cluster.h`) and watertight organic branch meshes via `bromesh::SdfGraph` JIT-compiled through `brass` (`sdf_mesh.h`).

## Building & Testing

Requires CMake 3.24+ and a C++20 compiler (MSVC 2022, GCC 12+, Clang 15+). A plain clone works out of the box — dependencies resolve from existing targets, sibling checkouts (`../bromath`, `../bromesh`, `../bronze`), or are fetched at configure time.

```sh
cmake -S . -B build
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

`ctest` runs `broflora_test`, `test_sdf_mesh`, `broflora_api_test`, and `broflora_api_test_gcstress` (with `BRONZE_GC_STRESS=1`). CI tests Linux (GCC/Clang), Windows (MSVC), and macOS/arm64 with coverage reporting.

## Research Attribution

`broflora` implements the multi-scale plant ecosystem model from:

> **Synthetic Silviculture: Multi-scale Modeling of Plant Ecosystems** — Makowski, Hädrich, Scheffczyk, Michels, Pirk, and Pałubicki (2019), *ACM Trans. Graph.* 38(4), Art. 131. [DOI: 10.1145/3306346.3323039](https://doi.org/10.1145/3306346.3323039)

All credit for the underlying model belongs to the original authors; see [`docs/reference.md`](docs/reference.md) for BibTeX.

## Documentation

| Document | Contents |
|---|---|
| [API & Build Reference](docs/reference.md) | Geometry emit APIs, prototypes, dependencies, CI, and BibTeX citation |
| [Auto-Flora Strategy](docs/auto-flora-strategy.md) | Section-by-section implementation map onto Makowski et al. 2019 |
| [Grove Example](examples/grove.cpp) | Minimal end-to-end driver writing emitted geometry to OBJ |

## License

MIT. See [LICENSE](LICENSE).
