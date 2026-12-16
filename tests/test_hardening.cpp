#include "test_framework.h"

#include "broflora/clumps.h"
#include "broflora/development.h"
#include "broflora/mesh_emit.h"
#include "broflora/senescence.h"
#include "broflora/sway.h"
#include "broflora/validate.h"
#include "broflora/vigor.h"
#include "broflora/world.h"
#include "broflora/world_io.h"

#include <cmath>
#include <limits>
#include <string>
#include <vector>

using namespace broflora;

TEST(hardening_degenerate_species_and_nan_inputs) {
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();

    WorldState world;
    BranchModulePrototype proto;
    proto.nodes.push_back({{0.0f, 0.0f, 0.0f}, 0.0f, 1.0f, 1.0f});
    proto.nodes.push_back({{0.0f, 1.0f, 0.0f}, 0.0f, 1.0f, 1.0f});
    proto.edges.push_back({0, 1});
    proto.rootNode = 0;
    proto.terminalNodes = {1};
    uint32_t pi = addPrototype(world, proto);
    addVoronoiSite(world, pi, 0.5f, 0.5f, 0);

    // Plant with NaN/Inf/negative/degenerate species params
    Plant p;
    p.origin = {nan, inf, -inf};
    p.species.growthScale = nan;
    p.species.pipeExp = -2.0f;
    p.species.apicalDominance = nan;
    p.species.terrainAnchorWeight = inf;
    p.species.clumpScale = nan;
    p.species.clumpFlat = nan;
    p.species.clumpFill = nan;
    p.species.clumpInner = nan;
    p.species.clumpGap = nan;
    p.species.leafSize = nan;
    p.species.maxAge = -1.0f;
    p.species.minVigor = 10.0f;
    p.species.maxVigor = 1.0f;

    BranchModuleInstance root;
    root.prototype = &world.prototypes[pi];
    root.parent = UINT32_MAX;
    root.bboxCenter = {nan, 0.0f, inf};
    root.bboxRadius = inf;
    p.modules.push_back(root);
    addPlant(world, p);

    // Negative / NaN / Inf dt must be ignored safely
    step(world, nan);
    step(world, inf);
    step(world, -1.0f);
    step(world, 0.0f);
    step(world, 1.0f);

    // Sway & clumps with NaN origin / params must not UB or crash
    auto sway = emitWorldSway(world);
    ClumpOptions copts;
    copts.radius = nan;
    copts.radiusJitter = nan;
    copts.spacing = nan;
    auto clumps = emitWorldClumps(world, copts);
    ASSERT(clumps.empty(), "NaN clumpScale emits no clumps");
    (void)sway;
}

TEST(hardening_malformed_plant_topology_and_empty_foliage) {
    WorldState world;
    BranchModulePrototype badProto;
    badProto.nodes.push_back({{0.0f, 0.0f, 0.0f}, 0.0f, 1.0f, 1.0f});
    badProto.rootNode = 999u; // OOB rootNode
    uint32_t pi = addPrototype(world, badProto);

    Plant p;
    BranchModuleInstance m0;
    m0.prototype = &world.prototypes[pi];
    m0.parent = UINT32_MAX;
    BranchModuleInstance m1;
    m1.prototype = &world.prototypes[pi];
    m1.parent = 999u; // OOB parent
    p.modules = {m0, m1};
    p.species.clumpScale = 0.0f; // leafless

    std::string err;
    ASSERT(!validate(p, &err), "validate catches OOB parent");

    // Vigor, develop, sway, clumps, mesh emit must survive malformed parent/rootNode without OOB
    runVigorPasses(p);
    developModules(p, 1.0f);
    auto sway = emitPlantSway(p);
    auto clumps = emitPlantClumps(p, ClumpOptions{});
    auto mesh = emitPlantMesh(p);
    ASSERT(clumps.empty(), "empty/leafless plant emits no clumps");
    (void)sway; (void)mesh;
}

TEST(hardening_world_io_empty_and_malformed) {
    // Empty world round-trip (exercises zero-length vec memcpy paths under UBSan)
    WorldState empty;
    std::string err;
    auto bytes = writeWorld(empty, &err);
    ASSERT(!bytes.empty(), "empty world serializes");
    WorldState decoded;
    ASSERT(readWorld(bytes.data(), bytes.size(), decoded, &err), "empty world deserializes cleanly");

    // Truncated / bogus blobs must fail cleanly without OOB or huge allocations
    ASSERT(!readWorld(nullptr, 0, decoded, &err), "null buffer rejected");
    uint8_t tiny[4] = {0x42, 0x46, 0x4c, 0x57};
    ASSERT(!readWorld(tiny, sizeof(tiny), decoded, &err), "truncated header rejected");
    std::vector<uint8_t> corrupt = bytes;
    if (corrupt.size() > 12) corrupt.resize(12);
    ASSERT(!readWorld(corrupt.data(), corrupt.size(), decoded, &err), "truncated payload rejected");
}
