#include "test_framework.h"

#include <cmath>

using namespace broflora;

// Wind deformation vertex attributes baked into vertex colors (RGBA).
TEST(mesh_emit_wind_deformation_vertex_attributes) {
    BranchModulePrototype proto;
    proto.nodes.push_back({{0.0f, 0.0f, 0.0f}, 0.0f, 1.0f, 1.0f});
    proto.nodes.push_back({{0.0f, 1.0f, 0.0f}, 0.0f, 1.0f, 1.0f});
    proto.edges.push_back({0, 1});
    proto.rootNode = 0;
    proto.terminalNodes = {1};

    Plant plant;
    plant.species.leafDiameter = 0.02f;

    BranchModuleInstance base;
    base.prototype = &proto;
    base.parent = UINT32_MAX;
    base.worldPos = {0.0f, 0.0f, 0.0f};
    base.diameter = 0.40f;

    BranchModuleInstance mid;
    mid.prototype = &proto;
    mid.parent = 0;
    mid.parentAttachTerminal = 1;
    mid.worldPos = {0.0f, 1.0f, 0.0f};
    mid.diameter = 0.20f;

    BranchModuleInstance tip;
    tip.prototype = &proto;
    tip.parent = 1;
    tip.parentAttachTerminal = 1;
    tip.worldPos = {0.0f, 2.0f, 0.0f};
    tip.diameter = 0.02f;

    plant.modules = {base, mid, tip};

    MeshData mesh = emitPlantMesh(plant, 6u);
    ASSERT(mesh.hasColors(), "mesh carries wind deformation colors");
    ASSERT(mesh.colors.size() == mesh.vertexCount() * 4, "4 floats per vertex color");

    float minBend = 1.0f, maxBend = 0.0f;
    float maxStiffness = 0.0f, minStiffness = 1.0f;

    for (size_t v = 0; v < mesh.vertexCount(); ++v) {
        float bend = mesh.colors[v * 4 + 0];
        float depth = mesh.colors[v * 4 + 1];
        float stiffness = mesh.colors[v * 4 + 2];
        float height = mesh.colors[v * 4 + 3];

        ASSERT(std::isfinite(bend) && bend >= -1e-4f && bend <= 1.0001f, "bend in [0, 1]");
        ASSERT(std::isfinite(depth) && depth >= -1e-4f && depth <= 1.0001f, "depth in [0, 1]");
        ASSERT(std::isfinite(stiffness) && stiffness >= -1e-4f && stiffness <= 1.0001f, "stiffness in [0, 1]");
        ASSERT(std::isfinite(height) && height >= -1e-4f && height <= 1.0001f, "height in [0, 1]");

        minBend = std::min(minBend, bend);
        maxBend = std::max(maxBend, bend);
        maxStiffness = std::max(maxStiffness, stiffness);
        minStiffness = std::min(minStiffness, stiffness);
    }

    ASSERT(minBend < 0.05f, "base of trunk has near-zero wind bend");
    ASSERT(maxBend > 0.3f, "tip of tree has significant wind bend");
    ASSERT(maxStiffness > 0.8f, "trunk base has high stiffness");
    ASSERT(minStiffness < 0.2f, "terminal tip has low stiffness");
}

// A trunk that forks into two limbs, each carrying a twig: the sway data a
// renderer bends the tree with.
TEST(sway_trunk_limbs_and_twigs) {
    static BranchModulePrototype stem;
    stem.nodes.push_back({{0.0f, 0.0f, 0.0f}, 0.0f, 1.0f, 1.0f});
    stem.nodes.push_back({{0.0f, 1.0f, 0.0f}, 0.0f, 1.0f, 1.0f});
    stem.edges.push_back({0, 1});
    stem.rootNode = 0;
    stem.terminalNodes = {1};
    static BranchModulePrototype fork;
    fork.nodes.push_back({{ 0.0f, 0.0f, 0.0f}, 0.0f, 1.0f, 1.0f});
    fork.nodes.push_back({{ 0.4f, 1.0f, 0.0f}, 0.0f, 1.0f, 1.0f});
    fork.nodes.push_back({{-0.4f, 1.0f, 0.0f}, 0.0f, 1.0f, 1.0f});
    fork.edges.push_back({0, 1});
    fork.edges.push_back({0, 2});
    fork.rootNode = 0;
    fork.terminalNodes = {1, 2};

    Plant plant;
    plant.species.leafDiameter = 0.02f;
    plant.origin = {2.0f, 0.0f, -1.0f};
    auto module = [&](const BranchModulePrototype* p, uint32_t parent, uint32_t attach,
                      bromath::Vec3 pos, float diameter) {
        BranchModuleInstance m;
        m.prototype = p;
        m.parent = parent;
        m.parentAttachTerminal = attach;
        m.worldPos = pos;
        m.diameter = diameter;
        return m;
    };
    plant.modules = {
        module(&stem, UINT32_MAX, 0, {2.0f, 0.0f, -1.0f}, 0.40f),
        module(&fork, 0, 1, {2.0f, 1.0f, -1.0f}, 0.20f),
        module(&stem, 1, 1, {2.4f, 2.0f, -1.0f}, 0.04f),
        module(&stem, 1, 2, {1.6f, 2.0f, -1.0f}, 0.04f),
    };

    const auto segs = emitPlantSegments(plant);
    const auto sway = emitPlantSway(plant);
    ASSERT(segs.size() == 5u && sway.size() == segs.size(), "one sway per segment");

    bool finite = true, inRange = true, continuous = true;
    float tipMax = 0.0f;
    for (size_t i = 0; i < segs.size(); ++i) {
        const auto& s = sway[i];
        finite = finite && std::isfinite(s.weightFrom) && std::isfinite(s.weightTo) &&
                 std::isfinite(s.phase) && std::isfinite(s.crownRadius) && std::isfinite(s.height);
        inRange = inRange && s.weightFrom >= 0.0f && s.weightTo <= 1.0001f &&
                  s.weightFrom <= s.weightTo + 1e-6f && s.phase >= 0.0f && s.phase < 1.0f;
        const int p = segs[i].parent;
        if (p >= 0 && sway[p].weightTo > 0.0f) {
            continuous = continuous && std::fabs(s.weightFrom - sway[p].weightTo) < 1e-5f &&
                         s.phase == sway[p].phase;
        }
        tipMax = std::max(tipMax, s.weightTo);
    }
    ASSERT(finite, "sway finite");
    ASSERT(inRange, "weights in [0, 1] rising along a branch, phase in [0, 1)");
    ASSERT(continuous, "a twig takes its limb's weight and phase where it joins");

    // Segment 0 is the trunk: rooted at the plant's origin, it does not bend
    // as a limb. The fork's two edges start the limbs at weight 0.
    ASSERT(sway[0].weightFrom == 0.0f && sway[0].weightTo == 0.0f, "trunk weight 0");
    ASSERT(sway[1].weightFrom == 0.0f && sway[2].weightFrom == 0.0f, "limbs leave the trunk at weight 0");
    ASSERT(sway[1].phase != sway[2].phase, "limbs move on their own phases");
    ASSERT(std::fabs(tipMax - 1.0f) < 1e-5f, "twig tips reach weight 1");
    ASSERT(std::fabs(sway[0].root.x - 2.0f) < 1e-6f && std::fabs(sway[0].root.z + 1.0f) < 1e-6f,
           "root is the plant's origin");
    ASSERT(sway[0].height > 1.5f, "height reaches the twig tips");
    ASSERT(sway[0].crownRadius > 0.1f && sway[0].crown.y > 1.0f, "crown sits up in the branches");

    // The bark mesh carries the records: 16 floats a vertex, wood (no
    // flutter axis, no crown radius), weights from the trunk's 0 to 1.
    MeshData mesh = emitPlantMesh(plant, 6u);
    ASSERT(mesh.hasVegetation(), "bark mesh carries vegetation");
    ASSERT(mesh.validate(), "mesh validates with vegetation");
    float wMin = 1.0f, wMax = 0.0f;
    bool wood = true;
    for (size_t v = 0; v < mesh.vertexCount(); ++v) {
        const float* r = &mesh.vegetation[v * kVegetationFloats];
        wMin = std::min(wMin, r[11]);
        wMax = std::max(wMax, r[11]);
        wood = wood && r[7] == 0.0f && r[12] == 0.0f;
    }
    ASSERT(wood, "bark records are wood");
    ASSERT(wMin == 0.0f && wMax > 0.99f, "bark weights span trunk to tip");

    // Leaves placed on the twigs take their segment's sway, anchored at the
    // leaf with its +Z as the axis.
    bromesh::LeafPlacementOptions lo;
    lo.maxRadius = 1.0f;
    lo.minDepth = 2;
    lo.perUnitLength = 20.0f;
    auto pl = bromesh::placeLeavesOnBranches(segs, lo);
    ASSERT(pl.count() > 0u && pl.segment.size() == pl.count(), "leaves know their segment");
    auto veg = leafVegetation(pl, segs, sway);
    ASSERT(veg.size() == pl.count() * kVegetationFloats, "one record per leaf");
    bool leafOk = true;
    for (size_t i = 0; i < pl.count(); ++i) {
        const float* r = &veg[i * kVegetationFloats];
        const bromath::Vec3 axis = unpackSwayAxis(r[12]);
        const bromath::Vec3 F{pl.transforms[i * 16 + 2], pl.transforms[i * 16 + 6], pl.transforms[i * 16 + 10]};
        float phase = -1.0f;
        unpackSwayTwig(r[13], &phase);
        const float want = sway[static_cast<size_t>(pl.segment[i])].phase;
        leafOk = leafOk && std::fabs(bromath::vlen(axis) - 1.0f) < 1e-3f &&
                 bromath::vdot(axis, F) > 0.999f * bromath::vlen(F) && r[7] > 0.0f &&
                 r[8] == pl.transforms[i * 16 + 3] && r[11] > 0.0f &&
                 std::fabs(phase - want) <= 1.0f / 64.0f;
    }
    ASSERT(leafOk, "leaf records: unit axis along the leaf, crown radius, anchor at the leaf, its limb's phase");

    // The levels as cantilevers: one trunk a plant; each limb and its twigs
    // share terms down the limb; the twigs are no slower than their limb.
    // (This plant is small and stout, so its limbs and sprays both ring at
    // the 12 Hz cap; its limbs are as long as its trunk, so a limb need not
    // be quicker than the trunk; it carries no leaves, so nothing deflects.)
    for (size_t i = 0; i < segs.size(); ++i) {
        ASSERT(sway[i].trunk.freq == sway[0].trunk.freq && sway[i].trunk.sway == sway[0].trunk.sway,
               "one trunk a plant");
        const int p = segs[i].parent;
        if (p >= 0 && sway[p].limb.freq > 0.0f) {
            ASSERT(sway[i].limb.freq == sway[p].limb.freq && sway[i].twig.freq == sway[p].twig.freq,
                   "a limb's segments share its terms");
        }
    }
    ASSERT(sway[0].limb.freq == 0.0f && sway[0].limb.sway == 0.0f, "the trunk is no limb");
    ASSERT(sway[0].trunk.freq > 0.0f && std::fabs(sway[0].trunk.length - sway[0].height) < 1e-5f,
           "the trunk is the plant's height");
    for (size_t i = 1; i < 3; ++i) {
        ASSERT(sway[i].limb.freq > 0.0f && sway[i].limb.length > 1.0f, "each limb is a cantilever");
        ASSERT(sway[i].twig.freq >= sway[i].limb.freq && sway[i].twig.length < sway[i].limb.length,
               "a twig is shorter and no slower than its limb");
        ASSERT(sway[i].limb.sway == 0.0f && sway[i].twig.sway == 0.0f, "no leaves, no deflection");
    }
}

// The trunk as its stem bends: strained alike along its length, so the
// slim top bends most, a slender stem leans further than a stout one, and
// a heavier crown rings slower.
TEST(sway_stem_terms) {
    // A 10 m stem tapering from `d0` to `d1`, its crown's drag and mass at 8 m.
    auto stem = [](float d0, float d1, float crownMass) {
        std::vector<SwayStemWood> wood;
        for (int k = 0; k < 20; ++k) {
            const float a = k / 20.0f, b = (k + 1) / 20.0f;
            wood.push_back({10.0f * a, 10.0f * b, 0.5f * (d0 + (d1 - d0) * a)});
        }
        std::vector<SwayStemLoad> load{{8.0f, 200.0f, crownMass}, {4.0f, 0.0f, 100.0f}};
        return swayStem(wood, load, 10.0f);
    };
    const Cantilever cone = stem(0.3f, 0.03f, 300.0f), column = stem(0.3f, 0.3f, 300.0f);
    ASSERT(cone.freq > 0.1f && cone.freq < 2.0f && cone.length == 10.0f, "a 10 m stem sways below 2 Hz");
    ASSERT(cone.sway > column.sway && cone.shape > column.shape, "a tapered top bends more, and nearer the top");
    ASSERT(column.shape > kSwayShapeRange[0] && cone.shape <= kSwayShapeRange[1], "the shape stays in its range");
    const Cantilever slender = stem(0.15f, 0.015f, 300.0f);
    ASSERT(std::fabs(slender.sway / cone.sway - 2.0f) < 0.05f, "half as thick leans twice as far (2 strain / d)");
    ASSERT(stem(0.3f, 0.03f, 1200.0f).freq < 0.6f * cone.freq, "a heavier crown rings slower");
    std::vector<SwayStemWood> wood{{0.0f, 10.0f, 0.15f}};
    ASSERT(swayStem(wood, {{8.0f, 0.0f, 300.0f}}, 10.0f).freq == 0.0f, "no drag: no lean (the caller's bare beam)");
}

// The stiffness terms: a cantilever's first mode by Rayleigh, f = sqrt(k / m)
// / 2 pi with k = 3 E I / L^3, and its tip deflection under drag F / k.
TEST(sway_cantilever_terms) {
    const float pi = 3.14159265f;
    auto rel = [](float a, float b) { return std::fabs(a / b - 1.0f); };
    auto bare = [](float d, float L, float area) { return CantileverLoad{swayBeamMass(d, L), area}; };

    // A bare uniform beam rings at Euler-Bernoulli's first mode,
    // (1.875^2 / 2 pi) sqrt(E I / (mu L^4)): Rayleigh's cubic shape is within 2%.
    const Cantilever base = swayCantilever(0.05f, 3.0f, bare(0.05f, 3.0f, 0.5f), 1.0f);
    const float mu = kSwayWoodDensity * pi * 0.25f * 0.05f * 0.05f;
    const float I = pi * std::pow(0.05f, 4.0f) / 64.0f;
    const float euler = 1.875f * 1.875f / (2.0f * pi) * std::sqrt(kSwayWoodModulus * I / (mu * std::pow(3.0f, 4.0f)));
    ASSERT(rel(base.freq, euler) < 0.02f, "a bare beam rings at Euler-Bernoulli's first mode");
    ASSERT(base.length == 3.0f, "the length is kept");
    // Its deflection is the drag over the tip stiffness.
    const float F = 0.5f * kSwayAirDensity * kSwayDrag * 0.5f * kSwayReferenceWind * kSwayReferenceWind;
    ASSERT(rel(base.sway * 3.0f, F / (3.0f * kSwayWoodModulus * I / 27.0f)) < 1e-4f, "sway = F / (k L)");

    // Thicker, at one length and load: stiffer, so it deflects less (d^-4)
    // and rings faster (d, as a bare beam).
    const Cantilever thick = swayCantilever(0.10f, 3.0f, bare(0.10f, 3.0f, 0.5f), 1.0f);
    ASSERT(rel(thick.sway * 16.0f, base.sway) < 1e-4f, "twice as thick deflects 16x less");
    ASSERT(rel(thick.freq, 2.0f * base.freq) < 1e-4f, "twice as thick rings twice as fast");

    // Longer, at one diameter and load: slower (L^-2) and floppier (L^2).
    const Cantilever longer = swayCantilever(0.05f, 6.0f, bare(0.05f, 6.0f, 0.5f), 1.0f);
    ASSERT(rel(longer.freq * 4.0f, base.freq) < 1e-4f, "twice as long rings 4x slower");
    ASSERT(rel(longer.sway, 4.0f * base.sway) < 1e-4f, "twice as long deflects 4x more");

    // More leaf face: more drag, more deflection, no change in frequency.
    const Cantilever leafy = swayCantilever(0.05f, 3.0f, bare(0.05f, 3.0f, 1.0f), 1.0f);
    ASSERT(rel(leafy.sway, 2.0f * base.sway) < 1e-4f, "deflection follows the leaf face");
    ASSERT(leafy.freq == base.freq, "the face sets no frequency");

    // What it carries slows it: four times the mode's mass, half the frequency.
    const Cantilever laden = swayCantilever(0.05f, 3.0f, CantileverLoad{4.0f * swayBeamMass(0.05f, 3.0f), 0.5f}, 1.0f);
    ASSERT(rel(laden.freq, 0.5f * base.freq) < 1e-4f && laden.sway == base.sway, "carried mass slows, not bends");

    // The gain softens: a quarter of the stiffness, half the frequency, 4x the sway.
    const Cantilever soft = swayCantilever(0.05f, 3.0f, bare(0.05f, 3.0f, 0.5f), 4.0f);
    ASSERT(rel(soft.freq, 0.5f * base.freq) < 1e-4f && rel(soft.sway, 4.0f * base.sway) < 1e-4f,
           "the gain divides the stiffness");

    // At a tree's proportions the thickest is the slowest: a 10 m trunk of
    // 0.4 m holding a crown (its wood and leaves, 2 t in the mode) against a
    // leafy spray. The trunk also deflects less for its length.
    const Cantilever trunk = swayCantilever(0.4f, 10.0f, CantileverLoad{2000.0f, 30.0f}, kSwayTrunkGain);
    const Cantilever spray = swayCantilever(kSwaySprayDiameter, kSwaySprayLength,
                                            CantileverLoad{swayBeamMass(kSwaySprayDiameter, kSwaySprayLength) + 0.01f, 0.04f},
                                            kSwayTwigGain);
    ASSERT(trunk.freq < 1.0f && trunk.freq > 0.1f, "a 10 m tree sways below 1 Hz");
    ASSERT(spray.freq > 3.0f * trunk.freq, "a spray is quicker than its tree");
    ASSERT(trunk.sway < spray.sway, "and the trunk deflects less for its length");

    // The mode's shape and the clamps.
    ASSERT(swayModeShape(0.0f) == 0.0f && swayModeShape(1.0f) == 1.0f && rel(swayModeShape(0.5f), 0.3125f) < 1e-6f,
           "mode shape s^2 (3 - s) / 2");
    ASSERT(swayCantilever(1.0f, 0.01f, CantileverLoad{}, 1.0f).freq == 12.0f, "frequency capped at 12 Hz");
    ASSERT(swayCantilever(0.001f, 50.0f, bare(0.001f, 50.0f, 100.0f), 1.0f).sway == 0.5f,
           "deflection capped at half the length");
    ASSERT(swayCantilever(0.05f, 3.0f, bare(0.05f, 3.0f, 0.0f), 1.0f).sway == 0.0f, "no leaves, no deflection");

    // The packed words round-trip within their quantisation.
    const Cantilever back = unpackSwayLimb(packSwayLimb(base));
    ASSERT(std::fabs(back.freq / base.freq - 1.0f) < 0.03f && std::fabs(back.sway / base.sway - 1.0f) < 0.03f &&
           std::fabs(back.length / base.length - 1.0f) < 0.03f, "limb word round-trips");
    Cantilever shaped = trunk;
    shaped.shape = 2.3f;
    const Cantilever tback = unpackSwayTrunk(packSwayTrunk(shaped));
    ASSERT(std::fabs(tback.freq / trunk.freq - 1.0f) < 0.012f && std::fabs(tback.sway / trunk.sway - 1.0f) < 0.012f &&
           std::fabs(tback.shape - 2.3f) < 0.05f, "trunk word round-trips");
    ASSERT(unpackSwayTrunk(packSwayTrunk(trunk)).shape == 0.0f, "an unset shape stays unset");
    float phase = 0.0f;
    const Cantilever wback = unpackSwayTwig(packSwayTwig(0.53f, spray), &phase);
    ASSERT(std::fabs(phase - 0.53f) <= 1.0f / 64.0f && std::fabs(wback.freq / spray.freq - 1.0f) < 0.12f,
           "twig word round-trips");
    ASSERT(packSwayLimb(Cantilever{}) == 0.0f, "no limb packs to zero");
    const bromath::Vec3 ax = unpackSwayAxis(packSwayAxis(bromath::Vec3{0.3f, -0.8f, -0.52f}));
    ASSERT(bromath::vdot(ax, bromath::vnorm(bromath::Vec3{0.3f, -0.8f, -0.52f})) > 0.9999f, "axis round-trips");
    ASSERT(packSwayAxis(bromath::Vec3{0.0f, 0.0f, 0.0f}) == 0.0f, "no axis is wood");
}

