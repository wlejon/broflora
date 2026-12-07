# broflora Reference

Geometry emit APIs, prototype templates, build/dependency details, and citation info for `broflora`. For the section-by-section map onto Makowski et al. 2019, see [`auto-flora-strategy.md`](auto-flora-strategy.md).

## Simulation Model & Extensions

`broflora` implements three architectural tiers — **Branch Module**, **Plant Architecture**, and **Ecosystem** — ticking forward via `step(world, dt)`:

1. **Spatial light & shadow**: spatial-hash (`bromath::SpatialHash3D`) broad-phase sphere intersection (OpenMP-parallelized with deterministic replay) and global shadow grid attenuation.
2. **Vigor distribution**: extended two-pass Borchert–Honda vigor propagation (basipetal + acropetal).
3. **Module development**: pipe-model branch thickening and tropism.
4. **Spawning**: prototype-Voronoi module selection and collision/tropism-aware placement.
5. **Senescence & seeding**: climate-driven vigor modulation, branch shedding, flowering switch, and seedling placement.

Extensions beyond the paper:
- **Terrain coupling**: origin snap, root tilt to the surface normal, and slope-gated seeding.
- **Step observer**: optional per-phase `StepObserver` hook for instrumentation and debugging.

## Geometry Emit API

### Core Emit (`include/broflora/mesh_emit.h`)

Emits directly into `bromesh::MeshData` and `bromesh::BranchSegment`:

- **`emitPlantMesh` / `emitWorldMesh`** — faceted tapered-cylinder branch mesh.
- **`emitPlantSegments` / `emitWorldSegments`** — branch skeleton as `bromesh::BranchSegment`, ready for `bromesh::placeLeavesOnBranches` / `scatterLeaves`.
- **`emitPlantFoliage` / `emitWorldFoliage`** — per-segment `FoliageSample` (density mass plus the raw maturity, vigor, light, and senescence scalars it derives from), index-aligned with the segment lists.
- **`emitPlantBloomAnchors` / `emitWorldBloomAnchors`** — world-space bloom/fruit `BloomAnchor` candidates on terminal twigs of flowering plants.

### Extended Emit Paths, Presets & World I/O

- **`include/broflora/clumps.h`** — greedy crown `bromesh::LeafClump` extraction (`emitPlantClumps` / `emitWorldClumps` / `emitPlantsClumps`) and clump/leaf vegetation records matching GPU scatter.
- **`include/broflora/tubes.h`** — mitered bark `TubeSegment` walls (`tubeSegments`) with root flare and branch collar splits, plus `appendTubeVegetation`.
- **`include/broflora/sway.h`** — three-level cantilever (trunk / limb / twig) Rayleigh/Euler-Bernoulli wind-sway model with Cionco canopy shelter and 16-float vegetation records for renderers.
- **`include/broflora/leaf_cluster.h`** — botanical leaf arrangement (alternate, opposite, spiral, pine fascicle, compound pinnate phyllotaxy) on twigs and shoots, via `bromesh`'s leaf and scatter generators.
- **`include/broflora/sdf_mesh.h`** — watertight organic mesh for a plant or world: branch capsules smooth-unioned in a `bromesh::SdfGraph` and meshed by surface nets or marching cubes (JIT-compiled through `brass`).
- **`include/broflora/prototypes.h`** — ready-made `straightModule`, `forkModule`, `whorlModule`, and habit templates so callers get full crowns without hand-authoring node/edge graphs.
- **`include/broflora/presets.h`** — built-in broadleaf (oak, elm, beech, birch, willow, palm, cactus), conifer (pine, spruce, fir, cedar, redwood, cypress, juniper), and shrub/climber (boxwood, holly, hydrangea, hibiscus, lavender, succulent, vine, ivy) species presets registered under habit groups via `addSpeciesPreset` and `plantSpecies`.
- **`include/broflora/world_io.h`** — binary `writeWorld` / `readWorld` serialization and persistent `growCached` keyed by inputs plus `BROFLORA_SIM_HASH` (`simHash()`).

## Dependencies, Tests & CI

Dependencies (`bromath`, `bromesh`, and `bronze` with `brass`) are declared with `bro_dependency()` (`cmake/bro_deps.cmake`). Resolution checks an existing CMake target first (e.g. from `bro`), then a sibling working tree (`../bromath`, `../bromesh`, `../bronze`, …), then fetches the head of `main` at configure time. Override any path with `-DFETCHCONTENT_SOURCE_DIR_<NAME>=<path>`. `bronze` and `brass` compile inside `broflora`'s build tree so the JS binding (`src/api/`, `broflora_api`) matches the host's bronze ABI.

- **Test targets**: `ctest` runs `broflora_test` (simulation & emit suite), `test_sdf_mesh`, `broflora_api_test` (JS binding), and `broflora_api_test_gcstress` (GC stress under `BRONZE_GC_STRESS=1`). Non-test bench/report utilities `broflora_bench_nursery` and `broflora_preset_report` also build with tests.
- **Example driver**: `examples/grove.cpp` (`broflora_grove`) grows a world from scratch and writes it out as Wavefront OBJ.
- **CI**: builds and tests a plain clone on Linux (GCC and Clang), Windows (MSVC), and macOS/arm64, reporting coverage of `include/broflora/` and `src/`.

## Citation & BibTeX

The core ecosystem simulation logic, multi-scale growth algorithms, and plant–environment interaction models are based on:

> **Synthetic Silviculture: Multi-scale Modeling of Plant Ecosystems**
> Miłosz Makowski, Torsten Hädrich, Jan Scheffczyk, Dominik L. Michels, Sören Pirk, and Wojtek Pałubicki. 2019.
> *ACM Transactions on Graphics*, Vol. 38, No. 4, Article 131.
> [DOI: 10.1145/3306346.3323039](https://doi.org/10.1145/3306346.3323039)

All credit for the underlying model belongs to the original authors; any implementation choices or bugs are mine.

```bibtex
@article{makowski2019synthetic,
  author = {Makowski, Mi\l{}osz and H\"{a}drich, Torsten and Scheffczyk, Jan and Michels, Dominik L. and Pirk, S\"{o}ren and Pa\l{}ubicki, Wojtek},
  title = {Synthetic Silviculture: Multi-Scale Modeling of Plant Ecosystems},
  year = {2019},
  issue_date = {July 2019},
  publisher = {Association for Computing Machinery},
  volume = {38},
  number = {4},
  issn = {0730-0301},
  url = {https://doi.org/10.1145/3306346.3323039},
  doi = {10.1145/3306346.3323039},
  journal = {ACM Trans. Graph.},
  articleno = {131},
  numpages = {14}
}
```
