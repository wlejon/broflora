#include "broflora/spawning.h"

#include "bromath/rng.h"
#include "bromath/scalar.h"
#include "bromath/segment.h"
#include "bromath/spatial_hash.h"
#include "bromath/sphere.h"
#include "bromath/vec.h"
#include "internal_geom.h"
#include "internal_select.h"
#include "internal_spatial.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <unordered_set>
#include <utility>
#include <vector>

namespace broflora {

// development.cpp: a module's node positions at its age.
void refreshModuleNodePositions(BranchModuleInstance& m);

using bromath::Vec3;
using bromath::vdot;
using bromath::vlen2;
using bromath::vnorm;
using bromath::Sphere;
using bromath::sintersectVolume;
using bromath::randSigned;
using internal::rotateYawPitch;
using internal::nodeOffsetFromRoot;

// Defined in this TU; declared in internal_select.h so senescence.cpp
// (and any future caller) can share the same juvenile (D, λ) lookup.
const BranchModulePrototype* internal::pickPrototype(const WorldState& world, uint32_t group,
                                                    float dPrime, float lambda) {
    bool any = false;
    for (const auto& site : world.voronoi)
        if (site.group == group && site.prototypeIndex < world.prototypes.size()) { any = true; break; }
    uint32_t bestIdx = UINT32_MAX;
    float bestD2 = std::numeric_limits<float>::infinity();
    for (const auto& site : world.voronoi) {
        if (site.prototypeIndex >= world.prototypes.size()) continue;
        if (any && site.group != group) continue;
        float dd = site.determinacy - dPrime;
        float dl = site.apicalControl - lambda;
        float d2 = dd * dd + dl * dl;
        if (d2 < bestD2) { bestD2 = d2; bestIdx = site.prototypeIndex; }
    }
    return prototypeAt(world, bestIdx);
}

namespace {

// Prediction of a freshly-attached module's bbox + growth axis given a
// candidate (θ, ψ). Uses the prototype's *static* node positions so the
// gradient descent reasons about where the module will grow to, not its
// zero-extent newborn state.
struct OrientationHypothesis {
    Vec3  centre;
    float radius;
    Vec3  axis;       // unit vector, root → mean terminal, world space
    Vec3  tipOffset;  // root → mean terminal, world space (un-normalised) —
                      // the far end of the module's main-axis capsule
};

OrientationHypothesis predictHypothesis(const BranchModulePrototype& proto,
                                        Vec3 attachWorld, float theta, float psi) {
    OrientationHypothesis h;
    h.centre = attachWorld;
    h.radius = 0.0f;
    h.axis   = {0.0f, 1.0f, 0.0f};
    if (proto.nodes.empty() || proto.rootNode >= proto.nodes.size()) return h;

    const Vec3 root = proto.nodes[proto.rootNode].position;
    std::vector<Vec3> rotated;
    rotated.reserve(proto.nodes.size());
    Vec3 sum = {0.0f, 0.0f, 0.0f};
    for (const auto& nd : proto.nodes) {
        Vec3 loc = nd.position - root;
        Vec3 r   = rotateYawPitch(loc, psi, theta);
        rotated.push_back(r);
        sum += r;
    }
    Vec3 mean = sum * (1.0f / static_cast<float>(rotated.size()));
    float maxD2 = 0.0f;
    for (const auto& r : rotated) {
        maxD2 = std::max(maxD2, vlen2(r - mean));
    }
    h.centre = attachWorld + mean;
    h.radius = std::sqrt(maxD2);

    // Growth axis = the module's *central* direction: the mean of all
    // terminal positions relative to the root. Using a single terminal
    // (e.g. terminalNodes.front()) injects that arm's off-centre offset
    // into the axis, which for a radially-symmetric whorl is horizontal.
    // Rotating an off-centre axis by yaw ψ then couples ψ into
    // cos(axis, up), so the f_tropism objective gains a spurious preferred
    // ψ and the descent drives every module toward the *same* world yaw —
    // shearing the whole canopy off in one direction. Averaging the
    // terminals cancels the radial offsets (the whorl's mean is its
    // vertical trunk axis), restoring a ψ-independent tropism term.
    Vec3 axisLoc = {0.0f, 0.0f, 0.0f};
    if (!proto.terminalNodes.empty()) {
        for (uint32_t t : proto.terminalNodes) {
            if (t < proto.nodes.size()) axisLoc += proto.nodes[t].position - root;
        }
        axisLoc = axisLoc * (1.0f / static_cast<float>(proto.terminalNodes.size()));
    }
    // Degenerate fallback: a module whose terminals' mean coincides with
    // the root has no usable axis — keep the default up vector.
    if (vlen2(axisLoc) > 1e-12f) {
        Vec3 tip = rotateYawPitch(axisLoc, psi, theta);
        h.axis      = vnorm(tip);
        h.tipOffset = tip;          // world-relative far end of the main axis
    } else {
        h.tipOffset = mean;         // degenerate: capsule collapses near root
    }
    return h;
}

float evalDistribution(const BranchModulePrototype& proto,
                       const WorldState& world,
                       const bromath::SpatialHash3D& index,
                       Vec3 attachWorld, float theta, float psi,
                       Vec3 growthTarget,
                       float candRadius,
                       float w1, float w2,
                       std::vector<int32_t>& scratch) {
    OrientationHypothesis h = predictHypothesis(proto, attachWorld, theta, psi);
    // Broad-phase by the module's bounding sphere; narrow-phase with the
    // directional main-axis capsule. The candidate runs root → mean terminal.
    scratch.clear();
    if (std::isfinite(h.centre.x) && std::isfinite(h.centre.y) && std::isfinite(h.centre.z) &&
        std::isfinite(h.radius) && h.radius >= 0.0f) {
        index.radiusQuery(h.centre, h.radius, scratch);
    }
    const bromath::Capsule candCap{attachWorld, attachWorld + h.tipOffset, candRadius};
    float fc = 0.0f;
    for (int32_t nid : scratch) {
        uint32_t np, nmi;
        internal::unpackEntryId(nid, np, nmi);
        const auto& n = world.plants[np].modules[nmi];
        if (n.bboxRadius <= 0.0f) continue;
        // Penetration depth of the two branches' capsules — non-zero only
        // when the actual swept branches overlap, so a crossing is penalised
        // while a near-parallel neighbour the candidate merely shares a
        // bounding sphere with is not. Squared so deep interpenetration is
        // punished far harder than a graze.
        const bromath::Capsule nCap{n.worldPos, n.axisTip, n.diameter * 0.5f};
        float pen = bromath::capsulePenetration(candCap, nCap);
        if (pen > 0.0f) fc += pen * pen;
    }
    // f_tropism: 0 when the module's growth axis points exactly along the
    // desired growth direction, rising to 2 when antiparallel.
    float ft = 1.0f - vdot(h.axis, growthTarget);
    return w1 * fc + w2 * ft;
}

// Coordinate descent over (θ, ψ): on each iteration try the four
// axis-aligned ±step neighbours, take the first improving move, otherwise
// halve the step. Six iterations with a starting step of 0.4 rad covers
// the full hemisphere down to ~6 mrad — enough resolution given the
// objective is dominated by a few coarse features (overlap with a
// neighbour vs. clear sky).
void settleOrientation(const BranchModulePrototype& proto,
                       const WorldState& world,
                       const bromath::SpatialHash3D& index,
                       Vec3 attachWorld,
                       Vec3 growthTarget, float candRadius, float w1, float w2,
                       float& theta, float& psi,
                       std::vector<int32_t>& scratch) {
    float bestObj = evalDistribution(proto, world, index, attachWorld, theta, psi,
                                     growthTarget, candRadius, w1, w2, scratch);
    float step = 0.4f;
    for (int iter = 0; iter < 8 && step > 1e-3f; ++iter) {
        bool improved = false;
        const float dts[4] = { step, -step, 0.0f,  0.0f };
        const float dps[4] = { 0.0f,  0.0f, step, -step };
        for (int d = 0; d < 4; ++d) {
            float t = theta + dts[d];
            float p = psi   + dps[d];
            float o = evalDistribution(proto, world, index, attachWorld, t, p,
                                       growthTarget, candRadius, w1, w2, scratch);
            if (o < bestObj - 1e-6f) {
                bestObj = o;
                theta = t;
                psi   = p;
                improved = true;
                break;
            }
        }
        if (!improved) step *= 0.5f;
    }
}

} // namespace

void spawnModules(Plant& plant,
                  WorldState& world,
                  bromath::SpatialHash3D& index,
                  uint64_t& rng) {
    auto& mods = plant.modules;
    if (mods.empty()) return;

    const auto& sp = plant.species;
    const float lambda = plant.flowering ? sp.apicalControlMature : sp.apicalControl;
    const float D      = plant.flowering ? sp.determinacyMature   : sp.determinacy;
    const float vmax   = sp.maxVigor > 0.0f ? sp.maxVigor : 1.0f;

    // Pack (parent index, terminal id) into a 64-bit key so the
    // already-attached check is O(1). Drops the spawn pass from O(N²) to
    // O(N · #terminals) which matters once a plant has more than a few
    // hundred modules.
    auto key = [](uint32_t pidx, uint32_t term) {
        return (static_cast<uint64_t>(pidx) << 32) | term;
    };
    std::unordered_set<uint64_t> occupied;
    occupied.reserve(mods.size() * 2);
    for (const auto& m : mods) {
        if (m.parent != UINT32_MAX) {
            occupied.insert(key(m.parent, m.parentAttachTerminal));
        }
    }

    // We don't need to snapshot neighbours — the per-tick spatial hash
    // built by world.cpp already indexes every module's bbox sphere.
    // We do insert each freshly-settled sibling back into the same hash
    // so subsequent siblings (and subsequent plants' spawn pass within
    // this tick) treat it as an existing neighbour.

    const Vec3  up = vnorm(sp.tropismDir * -1.0f);
    const float orthotropy = std::max(0.0f, std::min(1.0f, sp.orthotropy));
    const float w1        = sp.distributionWeightCollisions;
    const float w2        = sp.distributionWeightTropism;

    // The habit: the leader (the root and its main children down) grows from
    // `prototypeGroup` with `orthotropy`, never aiming below the horizon;
    // every other axis from `lateralGroup` with `lateralOrthotropy`, as low
    // as `lateralElevation` allows.
    const uint32_t leaderGroup = sp.prototypeGroup;
    const uint32_t lateralGroup = sp.lateralGroup == Species::kSameGroup ? leaderGroup : sp.lateralGroup;
    // Laterals with a set-point angle (lateralOrthotropy given) aim at it.
    const bool lateralSetPoint = !std::isnan(sp.lateralOrthotropy);
    const float lateralReturn = lateralSetPoint ? std::max(0.0f, std::min(1.0f, sp.lateralOrthotropy)) : 0.0f;
    const float lateralGsa = std::max(-1.5f, std::min(1.5f, sp.lateralElevation));

    std::vector<BranchModuleInstance> spawns;
    const uint32_t modCount = static_cast<uint32_t>(mods.size());

    // Each module's axis order: 0 on the leader, a lateral one more than the
    // axis it leaves (parents precede children).
    std::vector<uint16_t> order(modCount, 0);
    for (uint32_t i = 0; i < modCount; ++i) {
        const uint32_t p = mods[i].parent;
        if (p != UINT32_MAX && p < i)
            order[i] = static_cast<uint16_t>(std::min<uint32_t>(order[p] + (mods[i].isMainChild ? 0u : 1u), 0xffffu));
    }
    // Axes of the deepest order a species branches to only lengthen.
    const uint32_t maxOrder = sp.maxBranchOrder > 0.0f ? static_cast<uint32_t>(sp.maxBranchOrder + 0.5f) : 0xffffu;
    // The crown envelope (Species::crownSlope): how far out a lateral may
    // grow at a height, from the plant's top down.
    const bool envelope = sp.crownSlope > 0.0f || sp.crownRadiusMax > 0.0f;
    float plantTop = plant.origin.y;
    if (envelope)
        for (const auto& m : mods) plantTop = std::max(plantTop, std::max(m.worldPos.y, m.axisTip.y));
    const auto envelopeAt = [&](float y) {
        float r = sp.crownSlope > 0.0f ? sp.crownBase + sp.crownSlope * std::max(0.0f, plantTop - y)
                                       : std::numeric_limits<float>::infinity();
        if (sp.crownRadiusMax > 0.0f) r = std::min(r, sp.crownRadiusMax);
        return r;
    };

    // Scratch buffer reused by every radiusQuery in settleOrientation.
    std::vector<int32_t> queryScratch;

    for (uint32_t i = 0; i < modCount; ++i) {
        auto& u = mods[i];
        if (!u.prototype) continue;
        if (u.age < sp.moduleMatureAge) continue;

        const auto& terms = u.prototype->terminalNodes;
        if (terms.empty()) continue;

        // Local Q at the parent — `light` is stamped by the light pass
        // and untouched by the basipetal accumulation (which writes to
        // `subtreeLight`). Paper §3.4: q(n_i) = Q(u) / #n.
        const float perTerminal = u.light / static_cast<float>(terms.size());
        if (perTerminal <= sp.minVigor) continue;

        const float dPrime = u.vigor * D / vmax;

        for (uint32_t k = 0; k < terms.size(); ++k) {
            uint32_t termNode = terms[k];
            if (occupied.count(key(i, termNode))) continue;

            // The child continues the leader only from the leader's own
            // terminal 0; anything else starts or continues a lateral.
            const bool childLateral = order[i] > 0 || termNode != terms.front();
            if (termNode != terms.front() && order[i] >= maxOrder) continue;
            const BranchModulePrototype* proto =
                internal::pickPrototype(world, childLateral ? lateralGroup : leaderGroup, dPrime, lambda);
            if (!proto) continue;

            // Where this child will attach in world space — parent's
            // worldPos plus the parent's grown, tropism-curved terminal
            // offset. nodeOffsetFromRoot folds in both the orientation
            // and the per-node tropism so the descent reasons about
            // where the terminal actually sits, not its rigid pose.
            Vec3 attachWorld = u.worldPos + nodeOffsetFromRoot(sp, u, termNode);
            // Nothing buds above the species' height (Species::heightMax).
            if (sp.heightMax > 0.0f && attachWorld.y - plant.origin.y > sp.heightMax) continue;
            if (envelope && childLateral &&
                std::hypot(attachWorld.x - plant.origin.x, attachWorld.z - plant.origin.z) > envelopeAt(attachWorld.y))
                continue;

            // Growth target: continue the direction of the *twig* this
            // child sprouts from — the parent terminal's own incoming edge
            // (fork → tip), not the chord from the module root, which would
            // fold in the module's vertical trunk and pull every arm back
            // toward vertical. The twig direction carries the whorl's true
            // outward spread, so children inherit a distinct, genuinely
            // splayed heading per terminal; lifting it toward up by
            // `orthotropy` then sets how strongly the crown rises vs.
            // spreads. A child off an outward twig keeps growing outward —
            // building a crown instead of a vertical whip.
            uint32_t termParent = u.prototype->rootNode;
            for (const auto& e : u.prototype->edges) {
                if (e.b == termNode) { termParent = e.a; break; }
                if (e.a == termNode) { termParent = e.b; break; }
            }
            Vec3 armOff = nodeOffsetFromRoot(sp, u, termNode)
                        - nodeOffsetFromRoot(sp, u, termParent);
            if (vlen2(armOff) <= 1e-8f) {
                armOff = nodeOffsetFromRoot(sp, u, termNode)
                       - nodeOffsetFromRoot(sp, u, u.prototype->rootNode);
            }
            Vec3 armDir = (vlen2(armOff) > 1e-8f) ? vnorm(armOff) : up;
            Vec3 growthTarget;
            if (childLateral && lateralSetPoint) {
                // A lateral with a gravitropic set point: keep the arm's
                // heading, turn its elevation `lateralReturn` of the way to
                // the set-point angle. Boughs stay in their tier rather than
                // creeping upward module by module into rival leaders.
                const float e = vdot(armDir, up);
                Vec3 flat = armDir - up * e;
                if (vlen2(flat) < 1e-6f) {
                    // Straight up or down: head out the way the parent's
                    // module leaves its own root.
                    flat = u.axisTip - u.worldPos;
                    flat = flat - up * vdot(flat, up);
                    if (vlen2(flat) < 1e-8f) flat = Vec3{1.0f, 0.0f, 0.0f} - up * up.x;
                }
                flat = vnorm(flat);
                const float armElev = std::asin(std::max(-1.0f, std::min(1.0f, e)));
                const float elev = armElev + (lateralGsa - armElev) * lateralReturn;
                growthTarget = flat * std::cos(elev) + up * std::sin(elev);
            } else {
                growthTarget = armDir + (up - armDir) * orthotropy;
                growthTarget = vlen2(growthTarget) > 1e-8f ? vnorm(growthTarget) : up;

                // Shoots are negatively gravitropic: they never *aim* below
                // the horizon. An outward arm on a steeply-tilted module can
                // point downward, and continuing it would drive the branch
                // into the ground. Clamp the target into the upper hemisphere
                // (relative to the species' up axis); the per-node
                // gravitropic bend still lets mature branches droop slightly,
                // but new growth always heads up-and-out. Falls back to
                // straight up if the arm was pointing straight down.
                const float upDot = vdot(growthTarget, up);
                if (upDot < 0.0f) {
                    growthTarget = growthTarget - up * upDot;   // project onto horizon
                    growthTarget = (vlen2(growthTarget) > 1e-6f) ? vnorm(growthTarget) : up;
                }
            }

            // Seed (θ, ψ) directly from the target direction so the descent
            // starts aligned (the child prototype's mean axis is ~vertical,
            // so rotateYawPitch({0,1,0}, ψ, θ) = (sinψ sinθ, cosθ, cosψ sinθ)
            // inverts to θ = acos(target.y), ψ = atan2(target.x, target.z)).
            // A small rng jitter keeps re-seeds varied while a fixed seed
            // stays deterministic.
            const float jitter = 0.05f;
            const float gy = std::max(-1.0f, std::min(1.0f, growthTarget.y));
            float theta = std::acos(gy) + jitter * randSigned(rng);
            float psi   = std::atan2(growthTarget.x, growthTarget.z)
                          + jitter * randSigned(rng);
            // Collision-capsule radius for the candidate branch — the parent's
            // pipe-model thickness where it attaches (floored at the leaf
            // radius so a thin twig still keeps a little clearance).
            const float candRadius =
                std::max(u.diameter, sp.leafDiameter) * 0.5f;
            settleOrientation(*proto, world, index, attachWorld,
                              growthTarget, candRadius, w1, w2, theta, psi,
                              queryScratch);

            BranchModuleInstance child;
            child.prototype = proto;
            child.parent = i;
            child.parentAttachTerminal = termNode;
            child.age = 0.0f;
            child.vigor = perTerminal;
            child.light = perTerminal;
            // The prototype's first listed terminal (terminal 0) grows the main
            // apical meristem (paper §3.2). Tagging at spawn time keeps the
            // λ-weighted vigor split independent of insertion order.
            child.isMainChild = (!terms.empty() && termNode == terms.front());
            child.orientation.theta = theta;
            child.orientation.psi   = psi;
            // Where it attaches (development's own worldPos) and its nodes
            // at age 0, so a world emitted before the next tick draws the
            // newborn as the bud it is, there, not full grown at the
            // world's origin. Development recomputes both next tick (the
            // simulation reads neither before then); the bbox waits for it.
            child.worldPos = attachWorld;
            refreshModuleNodePositions(child);
            spawns.push_back(child);
            occupied.insert(key(i, termNode));

            // Subsequent siblings cannot see this one for collision-aware
            // descent: inserting its sphere into the spatial hash here
            // would create an id pointing at a module that doesn't exist
            // yet (mods isn't appended until the end of this function),
            // and evalDistribution dereferences modules[id] to read bbox
            // geometry. The insertion used to live here but was a no-op
            // in practice (the dereferenced uninitialised bbox carried a
            // zero radius, so intersection volume was always zero), and
            // an out-of-range crash in Debug builds.
        }
    }

    if (!spawns.empty()) {
        mods.insert(mods.end(), spawns.begin(), spawns.end());
    }
}

} // namespace broflora
