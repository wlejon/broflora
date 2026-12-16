#include "broflora/senescence.h"

#include "bromath/rng.h"
#include "bromath/vec.h"
#include "internal_env.h"
#include "internal_select.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>

namespace broflora {

using bromath::Vec2;
using bromath::Vec3;
using bromath::randFloat01;
using bromath::randGaussian2D;
using internal::soilBlockedAt;
using internal::terrainHeightAt;
using internal::terrainSlopeAt;

namespace {

// Climate adaptation σ — 2D Gaussian over (T - T_A), (P - P_A).
float climateAdapt(const Species& sp, const GlobalClimate& clim, float elevation) {
    float T = climateTempAt(clim, elevation);
    float P = clim.annualPrecip;
    float dT = (T - sp.climateOptT) / (sp.climateSigT > 0.0f ? sp.climateSigT : 1.0f);
    float dP = (P - sp.climateOptP) / (sp.climateSigP > 0.0f ? sp.climateSigP : 1.0f);
    return std::exp(-0.5f * (dT * dT + dP * dP));
}

// Build a single-module seedling. Picks the prototype using the species'
// juvenile (D, λ) — the same Voronoi lookup spawnModules does — so the
// first module a seedling grows is consistent with the species character.
bool makeSeedling(const WorldState& world, const Species& species, Vec3 origin,
                  Plant& out) {
    // For a seedling the parent vigor at instantiation is rootVigorMax —
    // hand that into the dPrime formula so dPrime = D (the juvenile pole).
    const float vmax = species.maxVigor > 0.0f ? species.maxVigor : 1.0f;
    const float dPrime = species.rootVigorMax * species.determinacy / vmax;
    const BranchModulePrototype* proto =
        internal::pickPrototype(world, species.prototypeGroup, dPrime, species.apicalControl);
    if (!proto) return false;

    out.species = species;
    out.origin  = origin;
    out.age     = 0.0f;
    out.effectiveRootVigorMax = species.rootVigorMax;
    out.flowering = false;
    out.senescing = false;

    BranchModuleInstance root;
    root.prototype = proto;
    root.parent = UINT32_MAX;
    root.parentAttachTerminal = 0;
    root.age = 0.0f;
    root.vigor = species.minVigor * 2.0f;  // just above shed threshold
    root.light = 1.0f;
    root.worldPos = origin;  // so emit before the first develop pass is placed
    out.modules = {root};
    return true;
}

} // namespace

void ecosystemTick(WorldState& world, float dt, uint64_t& rng) {
    std::vector<Plant> newPlants;

    for (auto& plant : world.plants) {
        const auto& sp = plant.species;

        // --- Climate adaptation σ scales vigor cap.
        const float sigma = climateAdapt(sp, world.climate, plant.origin.y);
        plant.effectiveRootVigorMax = sp.rootVigorMax * sigma;

        // --- Senescence ramp once past p_max.
        if (plant.age >= sp.maxAge) {
            plant.senescing = true;
            float over = plant.age - sp.maxAge;
            float life = sp.maxAge > 0.0f ? sp.maxAge : 1.0f;
            float ramp = std::max(0.0f, 1.0f - over / life);
            plant.effectiveRootVigorMax *= ramp;
        }

        // --- Shed modules whose vigor has fallen below the threshold.
        // Skip freshly-spawned modules (age 0) so a not-yet-developed
        // node isn't immediately culled.
        //
        // Critical: dropping a module also kills every descendant — a
        // branch can't survive its parent. After marking, we compact in
        // place and remap the surviving `parent` indices via an
        // old → new index table. Without the cascade + remap, surviving
        // children would silently point at the wrong slot.
        const float vmin = sp.minVigor;
        auto& mods = plant.modules;
        std::vector<uint8_t> shed(mods.size(), 0);
        // Self-pruning (Species::crownLift): a bough leaving the leader
        // below that fraction of the plant's height goes, so the crown sits
        // on a bare trunk. `onLeader` marks the leader's own modules
        // (parents precede children).
        float liftY = -std::numeric_limits<float>::infinity();
        std::vector<uint8_t> onLeader;
        if (sp.crownLift > 0.0f && !mods.empty()) {
            float top = plant.origin.y;
            for (const auto& m : mods) top = std::max(top, std::max(m.worldPos.y, m.axisTip.y));
            liftY = plant.origin.y + std::min(sp.crownLift, 0.9f) * (top - plant.origin.y);
            onLeader.assign(mods.size(), 0);
            onLeader[0] = 1;
            for (size_t i = 1; i < mods.size(); ++i) {
                const uint32_t p = mods[i].parent;
                onLeader[i] = p != UINT32_MAX && p < i && onLeader[p] && mods[i].isMainChild;
            }
        }
        for (size_t i = 0; i < mods.size(); ++i) {
            const auto& m = mods[i];
            bool selfShed = (m.vigor < vmin && m.age > 0.0f);
            if (!onLeader.empty() && !onLeader[i] && m.parent < i && onLeader[m.parent] &&
                m.worldPos.y < liftY)
                selfShed = true;
            bool parentShed = (m.parent < i) && shed[m.parent];
            if (selfShed || parentShed) shed[i] = 1;
        }
        // Remap table: old index → new index (UINT32_MAX if shed).
        std::vector<uint32_t> remap(mods.size(), std::numeric_limits<uint32_t>::max());
        uint32_t writeIdx = 0;
        for (size_t i = 0; i < mods.size(); ++i) {
            if (!shed[i]) {
                remap[i] = writeIdx;
                if (writeIdx != i) mods[writeIdx] = mods[i];
                if (mods[writeIdx].parent < i) {
                    mods[writeIdx].parent = remap[mods[writeIdx].parent];
                } else if (mods[writeIdx].parent != UINT32_MAX) {
                    mods[writeIdx].parent = UINT32_MAX;
                }
                ++writeIdx;
            }
        }
        mods.resize(writeIdx);

        // --- First-flowering switch.
        if (!plant.flowering && plant.age > sp.floweringAge) {
            plant.flowering = true;
        }

        // --- Seeding (paper §3.5).
        //   F_eff = F_age · v̂_rootmax / v̄_root
        // The faster the plant's root vigor rises, the sooner it seeds.
        if (plant.flowering && !plant.senescing) {
            float rootVigor = plant.modules.empty() ? 0.0f : plant.modules.front().vigor;
            if (rootVigor > 1e-4f && sp.seedingRadius > 0.0f) {
                float fEff = sp.floweringAge * sp.rootVigorMax / rootVigor;
                if (plant.age > fEff) {
                    // Probability scales with σ — bad climates seed rarely.
                    float p = sigma * std::min(1.0f, dt);
                    if (randFloat01(rng) < p) {
                        Vec2 off = randGaussian2D(rng, sp.seedingRadius);
                        Vec3 origin = {plant.origin.x + off.x, plant.origin.y, plant.origin.z + off.y};
                        // Drop onto terrain if available; reject when
                        // soil is blocked or the slope is too steep for
                        // the species. Slope is measured as the angle
                        // between the surface normal and +Y, so the
                        // default π/2 cap admits everything that isn't
                        // an overhang.
                        origin.y = terrainHeightAt(world.terrain, origin, plant.origin.y);
                        bool slopeOk = (sp.maxSeedingSlope >= 1.5707963f)
                            || (terrainSlopeAt(world.terrain, origin) <= sp.maxSeedingSlope);

                        // Containment: a seed outside the shadow-grid
                        // footprint would grow in permanent full sun (no
                        // shadow cells exist there to occlude it) and
                        // never thin, so the population would diverge
                        // outward without bound. Keep seeding inside the
                        // simulated region.
                        bool inFootprint = internal::withinShadowXZ(world.shadow, origin);

                        // Recruitment: a seed only establishes where enough
                        // light reaches the ground. Shade-intolerant species
                        // need a bright gap; tolerant ones germinate deeper
                        // in shade. This is what bounds *density*: once the
                        // canopy closes, Q_G at the floor drops below the
                        // germination light and recruitment shuts off, so the
                        // stand converges to a stable population (and reopens
                        // as old plants die and gaps form).
                        const float qgFloor =
                            internal::shadowAt(world.shadow,
                                               {origin.x, origin.y + 0.5f, origin.z}, 1.0f);
                        const float germLight = 1.0f - sp.shadeTolerance;
                        bool litEnough = qgFloor >= germLight;

                        if (slopeOk && inFootprint && litEnough
                            && !soilBlockedAt(world.soil, origin)) {
                            Plant seedling;
                            if (makeSeedling(world, sp, origin, seedling)) {
                                newPlants.push_back(std::move(seedling));
                            }
                        }
                    }
                }
            }
        }
    }

    // Append new seedlings after iteration so we don't invalidate the loop.
    if (!newPlants.empty()) {
        world.plants.reserve(world.plants.size() + newPlants.size());
        for (auto& s : newPlants) world.plants.push_back(std::move(s));
    }

    // Drop fully-dead plants — senesced past zero AND no modules left.
    world.plants.erase(
        std::remove_if(world.plants.begin(), world.plants.end(),
            [](const Plant& p) {
                return p.effectiveRootVigorMax <= 0.0f && p.modules.empty();
            }),
        world.plants.end());
}

} // namespace broflora
