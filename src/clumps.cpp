#include "broflora/clumps.h"

#include <brass/codegen/kernel_jit.hpp>
#include "bromath/vec.h"
#include "internal_foliage.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <numeric>
#include <unordered_map>
#include <vector>

namespace broflora {

using bromath::Vec3;

namespace {

float mix01(uint64_t x) {
    x ^= x >> 33; x *= 0xff51afd7ed558ccdULL;
    x ^= x >> 33; x *= 0xc4ceb9fe1a85ec53ULL;
    x ^= x >> 33;
    return static_cast<float>((x >> 40) * (1.0 / 16777216.0));
}

// One plant's clumps, appended to `out`; `segBase` is the index of the
// plant's first segment in whatever list `segment` should index.
void plantClumpsInto(const Plant& plant, const ClumpOptions& opts, size_t segBase,
                     std::vector<bromesh::LeafClump>& out) {
    const auto segs = emitPlantSegments(plant);
    if (segs.empty()) return;
    const auto fol = emitPlantFoliage(plant);
    const auto sway = emitPlantSway(plant);
    if (fol.size() != segs.size() || sway.size() != segs.size()) return;

    const Vec3 crown = sway[0].crown;
    const float crownR = sway[0].crownRadius > 0.0f ? sway[0].crownRadius : 0.4f * sway[0].height;
    // The species scales its clumps (a conifer's sprays are a fraction of a
    // broadleaf's lobes for the same crown).
    // 0: leafless (a cactus's, a succulent's rosette, whose leaves are drawn
    // as its own wood).
    auto safeClamp = [](float v, float lo, float hi, float defVal) -> float {
        return std::isfinite(v) ? std::clamp(v, lo, hi) : defVal;
    };
    if (!std::isfinite(plant.species.clumpScale) || !(plant.species.clumpScale > 0.0f)) return;
    const float scale = plant.species.clumpScale;
    const float baseR = (std::isfinite(opts.radius) && opts.radius > 0.0f) ? opts.radius : opts.radiusOfCrown * crownR;
    const float R0 = scale * baseR;
    if (!std::isfinite(R0) || !(R0 > 0.0f)) return;
    const float leafSize = safeClamp(plant.species.leafSize > 0.0f ? plant.species.leafSize : 1.0f, 0.2f, 3.0f, 1.0f);
    const float leafMore = 1.0f / (leafSize * leafSize);
    // Flat clumps (Species::clumpFlat) stack closer up and down: the spacing
    // is measured with heights stretched by 1 / flat.
    const float flat = safeClamp(plant.species.clumpFlat > 0.0f ? plant.species.clumpFlat : 1.0f, 0.2f, 1.0f, 1.0f);
    const float reach = (std::isfinite(plant.species.clumpReach) && plant.species.clumpReach > 0.0f)
                            ? plant.species.clumpReach : 0.0f;
    const float fill = safeClamp(plant.species.clumpFill, 0.0f, 1.0f, 0.0f);
    const float inner = safeClamp(plant.species.clumpInner, 0.0f, 1.0f, 0.0f);
    // A self-pruned trunk (Species::crownLift) is bare: the short shoots its
    // leader's modules keep along it below the lift carry no foliage (its
    // boughs above may droop below the lift; their ends are far from the
    // axis and keep theirs).
    float liftY = -std::numeric_limits<float>::infinity();
    if (plant.species.crownLift > 0.0f) {
        float top = plant.origin.y;
        for (const auto& s : segs) top = std::max(top, std::max(s.from.y, s.to.y));
        liftY = plant.origin.y + std::min(plant.species.crownLift, 0.9f) * (top - plant.origin.y);
    }
    const float liftAxis = 0.25f * crownR;

    std::vector<int> kids(segs.size(), 0);
    for (const auto& s : segs) {
        if (s.parent >= 0 && static_cast<size_t>(s.parent) < segs.size()) ++kids[s.parent];
    }
    // Children that have grown any length: a shoot whose buds have only just
    // broken (its children still of no length) is still a tip.
    std::vector<int> grownKids(segs.size(), 0);
    for (const auto& s : segs) {
        if (s.parent >= 0 && static_cast<size_t>(s.parent) < segs.size() && bromath::vdist2(s.from, s.to) >= 1e-8f)
            ++grownKids[s.parent];
    }

    auto safeRound64 = [](double v) -> uint64_t {
        if (!std::isfinite(v)) return 0ULL;
        constexpr double kLim = 1e15;
        if (v < -kLim) v = -kLim;
        if (v > kLim) v = kLim;
        return static_cast<uint64_t>(std::llround(v));
    };
    const uint64_t seed = opts.seed
                        ^ (safeRound64(static_cast<double>(plant.origin.x) * 977.0) * 0x9E3779B97F4A7C15ULL)
                        ^ safeRound64(static_cast<double>(plant.origin.z) * 6007.0);

    struct Cand { size_t seg; float priority; float density; };
    std::vector<Cand> cands;
    for (size_t i = 0; i < segs.size(); ++i) {
        const auto& s = segs[i];
        if (s.depth < opts.minDepth) continue;
        if (s.radius > 0.0f && s.radius > opts.maxRadius) continue;
        if (bromath::vdist2(s.from, s.to) < 1e-12f) continue;
        if (s.to.y < liftY && std::hypot(s.to.x - plant.origin.x, s.to.z - plant.origin.z) < liftAxis) continue;
        const size_t gi = segBase + i;
        FoliageSample f = fol[i];
        // A filled crown (Species::clumpFill): new shoots carry their
        // foliage as they grow (a conifer's young leader and top boughs are
        // clothed, not bare), and every shoot tip carries it, wherever it
        // grows: a whorl's short shoots on a leader still lengthening are the
        // spire's foliage, though their module has gone on to branch.
        if (fill > 0.0f) {
            f.age01 = std::max(f.age01, 0.7f * fill);
            if (grownKids[i] == 0) {
                f.isTerminal = true;
                f.twigGrade01 = std::max(f.twigGrade01, internal::leafGrade(plant.species, 2.0f * s.radius));
            }
        }
        float w = opts.densityWeight.empty() ? foliageDensity(f)
                : gi < opts.densityWeight.size() ? opts.densityWeight[gi] : 0.0f;
        // Inner shoots clothed (Species::clumpInner): a shoot that has
        // branched on keeps as much as a tip in half light, so a shrub's
        // mound is foliage to its core and down to the ground, not a shell of
        // tips over bare stems.
        if (inner > 0.0f && opts.densityWeight.empty() && !f.isTerminal) {
            FoliageSample g = f;
            g.isTerminal = true;
            g.lightExposure01 = std::max(g.lightExposure01, 0.5f);
            g.twigGrade01 = std::max(g.twigGrade01, internal::leafGrade(plant.species, 2.0f * s.radius));
            w = std::max(w, inner * foliageDensity(g));
        }
        if (!(w >= opts.minDensity)) continue;
        const float outer = bromath::vlen(s.to - crown) / crownR;
        const float priority = outer + (kids[i] == 0 ? 0.3f : 0.0f) + 0.25f * mix01(seed + i);
        if (!std::isfinite(priority) || !std::isfinite(w)) continue;
        cands.push_back({i, priority, w});
    }
    std::sort(cands.begin(), cands.end(), [](const Cand& a, const Cand& b) {
        return a.priority > b.priority || (a.priority == b.priority && a.seg < b.seg);
    });

    // Accepted clumps on a grid of cells the size of the largest reach.
    const float jitter = safeClamp(opts.radiusJitter, 0.0f, 0.95f, 0.0f);
    const float rMax = R0 * (1.0f + jitter);
    // A crown filled to its core (clumpInner) packs its clumps closer: they
    // overlap into one mass instead of balls with stems between.
    // Species::clumpGap sets them apart (a pine's separate tufts).
    const float gap = safeClamp(plant.species.clumpGap > 0.0f ? plant.species.clumpGap : 1.0f, 0.5f, 4.0f, 1.0f);
    const float spacingOpt = (std::isfinite(opts.spacing) && opts.spacing > 0.0f) ? opts.spacing : 1.0f;
    const float spacing = spacingOpt * (1.0f - 0.4f * inner) * gap;
    const float cell = std::max(1e-4f, spacing * rMax);
    if (!std::isfinite(cell)) return;
    // Grid and spacing in the stretched space (heights over `flat`).
    const auto stretch = [&](const Vec3& p) { return Vec3{p.x, p.y / flat, p.z}; };
    auto quantCell = [&](float v) -> int64_t {
        const double q = std::floor(static_cast<double>(v) / static_cast<double>(cell));
        if (!std::isfinite(q)) return 0;
        constexpr double kLim = 1e15;
        if (q < -kLim) return -static_cast<int64_t>(kLim);
        if (q > kLim) return static_cast<int64_t>(kLim);
        return static_cast<int64_t>(q);
    };
    auto hashCell = [](int64_t x, int64_t y, int64_t z) -> uint64_t {
        return (static_cast<uint64_t>(x) * 73856093ULL) ^
               (static_cast<uint64_t>(y) * 19349663ULL) ^
               (static_cast<uint64_t>(z) * 83492791ULL);
    };
    auto key = [&](const Vec3& q) {
        return hashCell(quantCell(q.x), quantCell(q.y), quantCell(q.z));
    };
    std::unordered_map<uint64_t, std::vector<size_t>> grid;
    const size_t first = out.size();

    for (const Cand& c : cands) {
        const auto& s = segs[c.seg];
        Vec3 dir = s.to - s.from;
        const float dirLen = bromath::vlen(dir);
        if (!std::isfinite(dirLen) || dirLen <= 1e-12f) continue;
        dir = dir * (1.0f / dirLen);
        float r = R0 * (1.0f + jitter * (2.0f * mix01(seed ^ (c.seg * 0x2545F4914F6CDD1DULL)) - 1.0f));
        if (reach > 0.0f) {
            // No wider than its bough reaches from the axis.
            const float ax = std::hypot(s.to.x - plant.origin.x, s.to.z - plant.origin.z);
            if (std::isfinite(ax)) r = std::min(r, reach * ax + 0.25f * R0);
        }
        const Vec3 center = s.to + dir * (0.35f * r);
        const Vec3 sc = stretch(center);
        if (!std::isfinite(sc.x) || !std::isfinite(sc.y) || !std::isfinite(sc.z)) continue;

        bool clear = true;
        const int64_t cx = quantCell(sc.x);
        const int64_t cy = quantCell(sc.y);
        const int64_t cz = quantCell(sc.z);
        for (int64_t dz = -1; dz <= 1 && clear; ++dz)
            for (int64_t dy = -1; dy <= 1 && clear; ++dy)
                for (int64_t dx = -1; dx <= 1 && clear; ++dx) {
                    const uint64_t k = hashCell(cx + dx, cy + dy, cz + dz);
                    auto it = grid.find(k);
                    if (it == grid.end()) continue;
                    for (size_t j : it->second) {
                        const auto& o = out[j];
                        const float need = spacing * 0.5f * (r + o.radius);
                        if (bromath::vdist2(sc, stretch(o.center)) < need * need) { clear = false; break; }
                    }
                }
        if (!clear) continue;

        bromesh::LeafClump lc;
        lc.center = center;
        lc.radius = r;
        lc.dir = dir;
        // Smaller leaves (Species::leafSize), more of them: as much cover.
        lc.density = std::clamp(0.3f + 0.9f * c.density, 0.0f, 1.0f) * leafMore;
        lc.segment = static_cast<int32_t>(segBase + c.seg);
        grid[key(sc)].push_back(out.size());
        out.push_back(lc);
    }
    // Clumps in segment order: neighbouring clumps (and so their leaves)
    // stay near each other in memory.
    std::sort(out.begin() + static_cast<std::ptrdiff_t>(first), out.end(),
              [](const bromesh::LeafClump& a, const bromesh::LeafClump& b) { return a.segment < b.segment; });
}

size_t plantSegmentCount(const Plant& plant) {
    size_t n = 0;
    for (const auto& m : plant.modules) {
        if (m.prototype && !m.prototype->nodes.empty()) n += m.prototype->edges.size();
    }
    return n;
}

}  // namespace

std::vector<bromesh::LeafClump> emitPlantClumps(const Plant& plant, const ClumpOptions& opts) {
    std::vector<bromesh::LeafClump> out;
    plantClumpsInto(plant, opts, 0, out);
    return out;
}

std::vector<bromesh::LeafClump> emitWorldClumps(const WorldState& world, const ClumpOptions& opts) {
    const size_t nPlants = world.plants.size();
    std::vector<bromesh::LeafClump> out;
    if (nPlants == 0) return out;
    if (nPlants == 1) {
        plantClumpsInto(world.plants[0], opts, 0, out);
        return out;
    }
    std::vector<size_t> segBases(nPlants, 0);
    size_t base = 0;
    for (size_t i = 0; i < nPlants; ++i) {
        segBases[i] = base;
        base += plantSegmentCount(world.plants[i]);
    }
    std::vector<std::vector<bromesh::LeafClump>> perPlant(nPlants);
    brass::codegen::parallel_for(0, static_cast<int64_t>(nPlants), [&](int64_t b, int64_t e) {
        for (int64_t i = b; i < e; ++i) {
            const size_t idx = static_cast<size_t>(i);
            plantClumpsInto(world.plants[idx], opts, segBases[idx], perPlant[idx]);
        }
    });
    size_t total = 0;
    for (const auto& v : perPlant) total += v.size();
    out.reserve(total);
    for (const auto& v : perPlant) {
        out.insert(out.end(), v.begin(), v.end());
    }
    return out;
}

std::vector<bromesh::LeafClump> emitPlantsClumps(const WorldState& world, const std::vector<uint32_t>& plants,
                                                 const ClumpOptions& opts) {
    std::vector<bromesh::LeafClump> out;
    size_t base = 0;
    for (const uint32_t pi : plants) {
        if (pi >= world.plants.size()) continue;
        plantClumpsInto(world.plants[pi], opts, base, out);
        base += plantSegmentCount(world.plants[pi]);
    }
    return out;
}

std::vector<float> clumpLeafVegetation(const bromesh::LeafPlacements& pl,
                                       const std::vector<bromesh::LeafClump>& clumps,
                                       const std::vector<SegmentSway>& sway) {
    const size_t count = pl.count();
    std::vector<float> out(count * kVegetationFloats, 0.0f);
    if (pl.segment.size() != count) return out;
    auto evalRange = [&](int64_t b, int64_t e) {
        for (int64_t idx = b; idx < e; ++idx) {
            const size_t i = static_cast<size_t>(idx);
            const int32_t ci = pl.segment[i];
            if (ci < 0 || static_cast<size_t>(ci) >= clumps.size()) continue;
            const int32_t si = clumps[static_cast<size_t>(ci)].segment;
            if (si < 0 || static_cast<size_t>(si) >= sway.size()) continue;
            const float* M = &pl.transforms[i * 16];
            const Vec3 P{M[3], M[7], M[11]};
            Vec3 F{M[2], M[6], M[10]};
            const float fl = bromath::vlen(F);
            F = fl > 1e-8f ? F * (1.0f / fl) : Vec3{0.0f, 1.0f, 0.0f};
            const SegmentSway& s = sway[static_cast<size_t>(si)];
            writeVegetation(&out[i * kVegetationFloats], s, P, s.weightTo, F, true);
        }
    };
    if (count >= 256) {
        brass::codegen::parallel_for(0, static_cast<int64_t>(count), evalRange);
    } else {
        evalRange(0, static_cast<int64_t>(count));
    }
    return out;
}

void appendClumpVegetation(std::vector<float>& out, const SegmentSway& s) {
    SegmentSway tip = s;
    tip.weightFrom = s.weightTo;
    appendSegmentVegetation(out, tip);
}

} // namespace broflora
