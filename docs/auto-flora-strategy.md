# auto-flora strategy

Implementation map onto Makowski et al. 2019, *Synthetic Silviculture* (ACM TOG 38(4) Article 131, DOI 10.1145/3306346.3323039). Each section quotes the paper's algorithmic step and points to the `broflora` source that implements it.

## §1. Architectural tiers

| Paper | Code |
|---|---|
| Branch module `G=(N,E)` | `BranchModulePrototype`, `BranchModuleInstance` in `include/broflora/module.h` |
| Plant (tree of modules) | `Plant` in `include/broflora/plant.h` (modules in a flat topo-sorted vector) |
| Ecosystem | `WorldState` in `include/broflora/world.h` |

Modules are stored in a single `std::vector` per plant with parents always preceding children. Every simulation phase relies on this ordering.

## §3. Per-tick simulation loop

`step(WorldState&, float dt)` and `stepWithObserver(WorldState&, float dt, const StepObserver&)` in `src/world.cpp` snap plant origins to terrain, tilt root orientations by `terrainAnchorWeight`, build the spatial hash, and run phases A through F:

### A. Spatial constraints + light (`src/light.cpp`)

- Broad-phase neighborhood lookup via `bromath::SpatialHash3D` (built by `stepWithObserver()` before this call), parallelized across module blocks with OpenMP (`#pragma omp parallel for`) and replayed in deterministic walk order before summing closed-form sphere intersection volumes (`bromath::sintersectVolume`). Local exposure `Q(u) = exp(-Σ V)`.
- Global shadow grid `ShadowGrid` reset each tick, then attenuated cell-by-cell beneath each module's footprint.
- Effective light `Q_eff = lerp(s_tol, 1, Q · Q_G)` stamped into `BranchModuleInstance::light` (with raw `Q · Q_G` in `lightExposure`).

Approximation vs. paper: the shadow stamp uses `1 - exp(-k·r²)` per module instead of a beam integration.

### B. Vigor distribution (`src/vigor.cpp`, `runVigorPasses`)

- Basipetal: single reverse-topo pass accumulating each module's local light into `subtreeLight`.
- Acropetal: forward pass splits parent vigor between the `isMainChild` meristem (weight λ) and lateral siblings (weight 1-λ). Root vigor is clamped to `effectiveRootVigorMax`.

`isMainChild` is set at spawn time from the prototype's terminal order so the split is insertion-order independent.

### C. Module development (`src/development.cpp`)

- Age increment `dau/dt = S((v-v_min)/(v_max-v_min)) · g_p`.
- `refreshModuleNodePositions` walks each module's prototype tree and grows segments as `l_b = min(l_max, β·a_b)`, clipped to the static prototype edge length, cached on `BranchModuleInstance::nodePositions`.
- World position pass attaches each child at its parent's *grown* terminal node (so immature parents hand off short attach points).
- Tropism offset `τ(a_b) = g1·ĝ·g2 / (a_b + g1)` applied to `worldPos`.
- `computeBbox` produces the bounding sphere and directional main-axis collision capsule (`axisTip`) from the grown rotated node cloud.
- Pipe-model diameters: terminals seeded with `leafDiameter`, parents recursively accumulate `Σ d_c^pipeExp` then take the `1/pipeExp` root.
- Species growth/emission modifiers: `Species::sag` droops emitted shoots/boughs under gravity load (e.g. willow, palm fronds), and `Species::climb` wraps climbing plants (e.g. ivy) around a co-located host's `Plant::support` trunk/limb path.

### D. Spawning (`src/spawning.cpp`)

- Maturity gate (`age > moduleMatureAge`); per-terminal vigor `q(n_i) = Q(u)/#n` thresholded against `v_min`.
- Effective determinacy `D' = v_parent · D / v_max`; nearest-site lookup against `WorldState::voronoi` (`pickPrototype`), partitioned by habit `group` (`Species::prototypeGroup` / `lateralGroup`, falling back to all sites when a group has no entries).
- Orientation: coordinate descent on (θ, ψ) minimizing `ω1·f_collisions + ω2·f_tropism` using directional capsule-segment collisions against spatial-hash neighbors, with the target direction lifted toward the up axis by `Species::orthotropy` so crowns spread naturally instead of collapsing into a column. Hypothesis extents are built from the prototype's static extent (so newborn zero-size modules can still be reasoned about); each settled sibling is appended to the descent's neighbor list before the next sibling runs.

### E. Senescence + climate + seeding (`src/senescence.cpp`)

- Climate σ via 2D Gaussian over `(T(h), P)` vs species optima; multiplies `effectiveRootVigorMax`.
- Senescence linear ramp past `p_max`.
- Module shedding: descendants of a shed module are cascaded, then a single in-place compact remaps surviving `parent` indices via an old->new table.
- First-flowering switch (`plant.flowering = true`) reroutes vigor and spawning to the species' mature `(λ, D)`.
- Seeding when `p_t > F_age · v̂_rootmax / v̄_root`, σ-scaled probability per tick. Seedling placement: Gaussian offset, terrain height drop, soil-blocked rejection. New plants instantiated via `makeSeedling` using the species' juvenile `(D, λ)` Voronoi lookup.

### F. Climber support refresh (`src/mesh_emit.cpp`, `refreshSupports`)

- Updates `Plant::support` for climbing species (`Species::climb > 0`) from the trunk and leading limbs of a co-located non-climbing host plant.

## Boundaries

- `bromesh` is a hard sibling dependency wired in `CMakeLists.txt`. The geometry-emit boundary spans `include/broflora/mesh_emit.h` (tapered branch cylinders, `bromesh::BranchSegment` skeletons, `FoliageSample`, `BloomAnchor`), `clumps.h` (`bromesh::LeafClump` crown masses), `tubes.h` (mitered bark `TubeSegment` walls with root flares and branch collars), `sway.h` (three-level cantilever wind sway and 16-float vegetation records), `leaf_cluster.h` (phyllotactic foliage), and `sdf_mesh.h` (`bromesh::SdfGraph` smooth-union branch meshes).
- Determinism: every randomness source (`WorldState::rngState`, attractor sampling, seed placement) takes an explicit `uint64_t&` state via `bromath/rng.h` with no global RNGs.

## Open / approximations

- Acropetal vigor split is generalized to N children (the paper writes the two-child form). Mainline gets `λ·Q_main`; laterals share `(1-λ)·Q_lat` weighted by their own subtree light.
- Shadow attenuation is a heuristic, not a beam integration.
- Seeding probability `σ·min(1,dt)` is a per-tick scaling, not a derivation from the paper's continuous formulation.
- Spawn orientation uses coordinate descent (8 iterations, halving step) rather than an analytic gradient.
