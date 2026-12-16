#include "native_flora_internal.h"
#include "embed/embed_access.h"
#include "embed/embed_bind.h"

#include <brass/codegen/kernel_jit.hpp>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>

namespace broflora::api {

// ── FloraWorld brand ───────────────────────────────────────────────────────
// Lock-free O(1) brand check via Bronze's branded native handle slot.
namespace {

constexpr int kFloraWorldBrandTag = 0;

void destroyFloraWorldWrapper(void* p) {
    delete static_cast<FloraWorldWrapper*>(p);
}

} // namespace

Value makeFloraWorldHandle(FloraWorldWrapper* wrap, Value proto) {
    Value p = ev::isObject(proto) ? proto : ev::null();
    return ev::makeBrandedHandle(wrap, &destroyFloraWorldWrapper, &kFloraWorldBrandTag,
                                 p, ev::Finalize::InSweep);
}

FloraWorldWrapper* getWrapper(Value v) {
    return static_cast<FloraWorldWrapper*>(ev::handleDataWithBrand(v, &kFloraWorldBrandTag));
}

// Forward declarations of emit methods from native_flora_emit.cpp
Value jsEmitMesh(Value thisVal, std::span<const Value> args);
Value jsEmitSegments(Value thisVal, std::span<const Value> args);
Value jsEmitFoliage(Value thisVal, std::span<const Value> args);
Value jsEmitBloomAnchors(Value thisVal, std::span<const Value> args);
Value jsEmitPlantMesh(Value thisVal, std::span<const Value> args);
Value jsEmitPlantSegments(Value thisVal, std::span<const Value> args);
Value jsEmitPlantFoliage(Value thisVal, std::span<const Value> args);
Value jsEmitPlantBloomAnchors(Value thisVal, std::span<const Value> args);
Value jsEmitFoliageTransforms(Value thisVal, std::span<const Value> args);
Value jsEmitSegmentTransforms(Value thisVal, std::span<const Value> args);
Value jsEmitScatterSegments(Value thisVal, std::span<const Value> args);
Value jsEmitBranchTubes(Value thisVal, std::span<const Value> args);
Value jsEmitFoliageVegetation(Value thisVal, std::span<const Value> args);
Value jsEmitSegmentVegetation(Value thisVal, std::span<const Value> args);
Value jsEmitFoliageMesh(Value thisVal, std::span<const Value> args);
Value jsEmitPlantFoliageMesh(Value thisVal, std::span<const Value> args);
Value jsEmitBloomMesh(Value thisVal, std::span<const Value> args);
Value jsLeafCluster(Value thisVal, std::span<const Value> args);
Value jsEmitPlantSdfMesh(Value thisVal, std::span<const Value> args);
Value jsEmitWorldSdfMesh(Value thisVal, std::span<const Value> args);

static thread_local double s_windStrength = 0.0;
static thread_local double s_windDirX = 0.0;
static thread_local double s_windDirY = 0.0;
static thread_local double s_density = 1.0;
static thread_local double s_windTime = 0.0;

double getGlobalWindStrength() { return s_windStrength; }
double getGlobalWindDirX() { return s_windDirX; }
double getGlobalWindDirY() { return s_windDirY; }
double getGlobalWindTime() { return s_windTime; }
double getGlobalDensity() { return s_density; }
void setGlobalWind(double strength, double dirX, double dirY) {
    s_windStrength = strength;
    s_windDirX = dirX;
    s_windDirY = dirY;
}
void setGlobalDensity(double density) {
    s_density = density;
}
void updateGlobalWind(double dt) {
    s_windTime += dt;
}
void clearGlobalWind() {
    s_windStrength = 0.0;
    s_windDirX = 0.0;
    s_windDirY = 0.0;
    s_density = 1.0;
    s_windTime = 0.0;
}

// The wind model (native_flora_internal.h describes the contract). The sway
// is zero at y = 0 and grows with height; the gust wave is phased by ground
// position so neighbours move out of step. The tilt is a Rodrigues rotation
// by `tilt` about u = (dz, 0, -dx), the horizontal axis perpendicular to
// the wind, which carries +Y toward the wind direction; it is clamped to
// +-0.35 rad in both directions so a negative strength (wind reversed) is
// bounded the same as a positive one.
WindSway windSwayAt(float px, float py, float pz,
                    double windTime, double windStrength,
                    double dirX, double dirY) {
    float dx = static_cast<float>(dirX);
    float dz = static_cast<float>(dirY);
    const float dlen = std::hypot(dx, dz);
    if (dlen > 1e-6f) { dx /= dlen; dz /= dlen; }
    else { dx = 1.0f; dz = 0.0f; }

    const float strength = static_cast<float>(windStrength);
    const float time = static_cast<float>(windTime);

    const float height = std::max(0.0f, py);
    const float heightFactor = 0.04f * height + 0.015f * height * height;
    const float phase = px * 0.4f + pz * 0.4f;
    const float wave = std::sin(time * 2.8f + phase) * 0.7f + std::sin(time * 5.2f + phase * 1.7f) * 0.3f;
    const float sway = strength * heightFactor * (1.0f + 0.6f * wave);

    WindSway w{};
    const float offX = dx * sway;
    const float offZ = dz * sway;
    w.offset[0] = offX;
    w.offset[1] = -0.05f * (offX * offX + offZ * offZ) / (height + 0.1f);
    w.offset[2] = offZ;

    const float tilt = std::clamp(sway * 0.2f, -0.35f, 0.35f);
    const float c = std::cos(tilt);
    const float s = std::sin(tilt);
    const float t = 1.0f - c;
    w.rot[0][0] = c + dz * dz * t;  w.rot[0][1] = dx * s;  w.rot[0][2] = -dx * dz * t;
    w.rot[1][0] = -dx * s;          w.rot[1][1] = c;       w.rot[1][2] = -dz * s;
    w.rot[2][0] = -dx * dz * t;     w.rot[2][1] = dz * s;  w.rot[2][2] = c + dx * dx * t;
    return w;
}

void applyWindToTransforms(float* transforms, size_t count,
                           double windTime, double windStrength,
                           double dirX, double dirY) {
    if (!transforms || count == 0 || windStrength == 0.0) return;
    auto evalRange = [&](int64_t b, int64_t e) {
        for (int64_t idx = b; idx < e; ++idx) {
            const size_t i = static_cast<size_t>(idx);
            float* m = transforms + i * 16;
            const WindSway base = windSwayAt(m[3], m[7], m[11], windTime, windStrength, dirX, dirY);
            const WindSway tip = windSwayAt(m[3] + m[1], m[7] + m[5], m[11] + m[9],
                                            windTime, windStrength, dirX, dirY);
            m[3]  += base.offset[0];
            m[7]  += base.offset[1];
            m[11] += base.offset[2];
            for (int k = 0; k < 3; ++k) {
                const float b0 = m[k], b1 = m[4 + k], b2 = m[8 + k];
                m[k]     = tip.rot[0][0] * b0 + tip.rot[0][1] * b1 + tip.rot[0][2] * b2;
                m[4 + k] = tip.rot[1][0] * b0 + tip.rot[1][1] * b1 + tip.rot[1][2] * b2;
                m[8 + k] = tip.rot[2][0] * b0 + tip.rot[2][1] * b1 + tip.rot[2][2] * b2;
            }
        }
    };
    if (count >= 256) {
        brass::codegen::parallel_for(0, static_cast<int64_t>(count), evalRange);
    } else {
        evalRange(0, static_cast<int64_t>(count));
    }
}

void applyWindToMeshData(bromesh::MeshData& md,
                         double windTime, double windStrength,
                         double dirX, double dirY) {
    if (md.positions.empty() || windStrength == 0.0) return;
    const size_t nv = md.positions.size() / 3;
    const bool hasNormals = (md.normals.size() == md.positions.size());
    auto evalRange = [&](int64_t b, int64_t e) {
        for (int64_t idx = b; idx < e; ++idx) {
            const size_t i = static_cast<size_t>(idx);
            float* p = &md.positions[i * 3];
            const WindSway w = windSwayAt(p[0], p[1], p[2], windTime, windStrength, dirX, dirY);
            p[0] += w.offset[0];
            p[1] += w.offset[1];
            p[2] += w.offset[2];
            if (hasNormals) {
                float* n = &md.normals[i * 3];
                const float n0 = n[0], n1 = n[1], n2 = n[2];
                n[0] = w.rot[0][0] * n0 + w.rot[0][1] * n1 + w.rot[0][2] * n2;
                n[1] = w.rot[1][0] * n0 + w.rot[1][1] * n1 + w.rot[1][2] * n2;
                n[2] = w.rot[2][0] * n0 + w.rot[2][1] * n1 + w.rot[2][2] * n2;
            }
        }
    };
    if (nv >= 512) {
        brass::codegen::parallel_for(0, static_cast<int64_t>(nv), evalRange);
    } else {
        evalRange(0, static_cast<int64_t>(nv));
    }
}

namespace {

Value jsCreateWorld(Value /*thisVal*/, std::span<const Value> args) {
    // Rooting (embed.h: a raw Value is stale after any allocating call).
    // args[0] is a live root the collector updates, so every option read
    // goes through it rather than a copy. Each Value read below is consumed
    // by the very next call (as that call's receiver or argument) before
    // anything else allocates, and the prototype, which is held across the
    // world's construction, is rooted.
    auto world = std::make_unique<broflora::WorldState>();
    if (!args.empty() && ev::isObject(args[0])) {
        if (!seedField(args[0], "rngSeed", "bro.flora.createWorld: rngSeed", world->rngState)) {
            return ev::undefined();
        }
        readClimate(args[0], world->climate);
        if (!readShadow(args[0], world->shadow)) return ev::undefined();
    }

    Rooted proto(ev::undefined());
    ev::GlobalValue fwGlobal = ev::globalValue("FloraWorld");
    if (fwGlobal.found && ev::isObject(fwGlobal.value)) {
        proto.p.set(ev::getProperty(fwGlobal.value, "prototype"));
    } else {
        ev::GlobalValue broGlobal = ev::globalValue("bro");
        if (broGlobal.found && ev::isObject(broGlobal.value)) {
            Value flora = ev::getProperty(broGlobal.value, "flora");
            if (ev::isObject(flora)) {
                Value fw = ev::getProperty(flora, "FloraWorld");
                if (ev::isObject(fw)) {
                    proto.p.set(ev::getProperty(fw, "prototype"));
                }
            }
        }
    }
    // The 4-argument form is fatal on a non-object prototype, so a world made
    // before flora.js mounted FloraWorld is a bare handle (createWorld's JS
    // side re-parents it). The wrapper is made last, after every call that
    // can run user code (a getter), so an early return cannot leak it.
    auto* wrap = new FloraWorldWrapper{std::move(world)};
    return makeFloraWorldHandle(wrap, proto.get());
}

Value jsAddPrototype(Value /*thisVal*/, std::span<const Value> args) {
    if (args.size() < 2) return ev::fromDouble(-1.0);
    auto* w = getWrapper(args[0]);
    if (!w || !w->world) return ev::fromDouble(-1.0);

    broflora::BranchModulePrototype proto;
    switch (buildPrototype(args[1], proto)) {
        case BuildResult::Ok: break;
        case BuildResult::NotAPrototype: return ev::fromDouble(-1.0);
        case BuildResult::Threw: return ev::undefined();
    }
    uint32_t idx = broflora::addPrototype(*w->world, std::move(proto));
    return ev::fromDouble(static_cast<double>(idx));
}

Value jsAddVoronoiSite(Value /*thisVal*/, std::span<const Value> args) {
    if (args.size() < 2) return args.empty() ? ev::undefined() : args[0];
    auto* w = getWrapper(args[0]);
    if (w && w->world) {
        // An index past the prototype list is kept (validate() reports it and
        // spawning skips the site); one no uint32 can hold is an error.
        int64_t idx = 0;
        if (!intValue(args[1], "bro.flora.FloraWorld.addVoronoiSite: prototypeIndex", 0.0, kMaxUint32, idx)) {
            return ev::undefined();
        }
        const uint32_t protoIdx = static_cast<uint32_t>(idx);
        float det = 1.0f;
        if (args.size() >= 3) finiteFloat(args[2], det);
        float ac = 0.5f;
        if (args.size() >= 4) finiteFloat(args[3], ac);
        uint32_t group = 0;
        if (!optIntArg(args, 4, "bro.flora.FloraWorld.addVoronoiSite: group", 0.0, kMaxUint32 - 1.0, group))
            return ev::undefined();
        broflora::addVoronoiSite(*w->world, protoIdx, det, ac, group);
    }
    return args[0];
}

// speciesPresets() -> the preset names (broflora/presets.h).
Value jsSpeciesPresets(Value /*thisVal*/, std::span<const Value> /*args*/) {
    const auto& names = broflora::speciesPresetNames();
    return hostArrayOf(names.size(), [&](size_t i) { return ev::fromUtf8(names[i]); });
}

// The preset as {name, habit, rootPrototype, species}.
Value presetObject(const broflora::SpeciesHandle& h) {
    ev::Persistent o(ev::createObject());
    Value n = ev::fromUtf8(h.name);
    o.set(ev::setProperty(o.get(), "name", n));
    Value hb = ev::fromUtf8(h.habit);
    o.set(ev::setProperty(o.get(), "habit", hb));
    o.set(ev::setProperty(o.get(), "rootPrototype", ev::fromDouble(static_cast<double>(h.rootPrototype))));
    ev::Persistent sp(speciesObject(h.species));
    o.set(ev::setProperty(o.get(), "species", sp.get()));
    return o.get();
}

// addSpecies(world, name) -> the preset registered in the world (its
// modules and groups; again: the same ones), or null for an unknown name.
Value jsAddSpecies(Value /*thisVal*/, std::span<const Value> args) {
    if (args.size() < 2 || !ev::isString(args[1])) return ev::null();
    auto* w = getWrapper(args[0]);
    if (!w || !w->world) return ev::null();
    const auto h = broflora::addSpeciesPreset(*w->world, ev::toUtf8(args[1]));
    return h ? presetObject(*h) : ev::null();
}

// plantSpecies(world, name, spec) -> the plant index, or -1 for an unknown
// name. spec: {origin, age, species: a partial Species over the preset's}.
Value jsPlantSpecies(Value /*thisVal*/, std::span<const Value> args) {
    if (args.size() < 2 || !ev::isString(args[1])) return ev::fromDouble(-1.0);
    auto* w = getWrapper(args[0]);
    if (!w || !w->world) return ev::fromDouble(-1.0);
    auto h = broflora::addSpeciesPreset(*w->world, ev::toUtf8(args[1]));
    if (!h) return ev::fromDouble(-1.0);
    bromath::Vec3 origin{};
    float age = 0.0f;
    if (args.size() >= 3 && ev::isObject(args[2])) {
        Rooted spec(args[2]);
        // The preset's groups are its own: an override cannot move them.
        const uint32_t pg = h->species.prototypeGroup, lg = h->species.lateralGroup;
        applySpeciesPartial(ev::getProperty(spec, "species"), h->species);
        h->species.prototypeGroup = pg;
        h->species.lateralGroup = lg;
        readVec3Prop(spec, "origin", origin);
        readFloatField(spec, "age", age);
    }
    broflora::Plant& p = broflora::plantSpecies(*w->world, *h, origin);
    p.age = age;
    return ev::fromDouble(static_cast<double>(w->world->plants.size() - 1));
}

Value jsAddPlant(Value /*thisVal*/, std::span<const Value> args) {
    if (args.size() < 2) return ev::fromDouble(-1.0);
    auto* w = getWrapper(args[0]);
    if (!w || !w->world) return ev::fromDouble(-1.0);
    if (!ev::isObject(args[1])) return ev::fromDouble(-1.0);
    Rooted spec(args[1]);

    broflora::Plant p;
    p.species = {};
    applySpeciesPartial(ev::getProperty(spec, "species"), p.species);

    readVec3Prop(spec, "origin", p.origin);
    readFloatField(spec, "age", p.age);
    p.effectiveRootVigorMax = p.species.rootVigorMax;

    int64_t protoIdx = -1;
    if (!intField(spec, "prototypeIndex", "bro.flora.FloraWorld.addPlant: spec.prototypeIndex",
                  0.0, kMaxUint32, protoIdx)) {
        return ev::undefined();
    }
    if (protoIdx >= 0) {
        float initialVigor = p.species.minVigor * 2.0f;
        readFloatField(spec, "initialVigor", initialVigor);
        const auto* proto = broflora::prototypeAt(*w->world, static_cast<uint32_t>(protoIdx));
        if (!proto) return ev::fromDouble(-1.0);
        broflora::BranchModuleInstance root;
        root.prototype = proto;
        root.parent = UINT32_MAX;
        root.age = 0.0f;
        root.vigor = initialVigor;
        root.light = 1.0f;
        p.modules.push_back(root);
    }
    broflora::addPlant(*w->world, std::move(p));
    return ev::fromDouble(static_cast<double>(w->world->plants.size() - 1));
}

Value jsRemovePlant(Value /*thisVal*/, std::span<const Value> args) {
    if (args.size() < 2) return ev::fromBool(false);
    auto* w = getWrapper(args[0]);
    if (!w || !w->world) return ev::fromBool(false);
    size_t plantIdx = 0;
    if (!plantIndexOf(args[1], *w->world, plantIdx)) return ev::fromBool(false);
    bool ok = broflora::removePlant(*w->world, static_cast<uint32_t>(plantIdx));
    return ev::fromBool(ok);
}

Value jsStep(Value /*thisVal*/, std::span<const Value> args) {
    if (args.empty()) return ev::undefined();
    auto* w = getWrapper(args[0]);
    if (!w || !w->world) return args[0];
    if (args.size() < 2 || !ev::isNumber(args[1]))
        return ev::throwTypeError("step: dt must be a number");
    // A NaN, infinite or negative dt would poison simTime and every plant's
    // age for the life of the world, so it is refused rather than applied.
    const double dt = ev::toDouble(args[1]);
    if (!(dt >= 0.0 && dt <= 3.4e38))
        return ev::throwRangeError("step: dt must be a finite number >= 0");
    broflora::step(*w->world, static_cast<float>(dt));
    return args[0];
}

// grow(world, ticks, dt, cacheDir) -> { cached, key, ms, error? }
Value jsGrow(Value /*thisVal*/, std::span<const Value> args) {
    if (args.empty()) return ev::undefined();
    auto* w = getWrapper(args[0]);
    if (!w || !w->world) return ev::undefined();
    if (args.size() < 3 || !ev::isNumber(args[1]) || !ev::isNumber(args[2]))
        return ev::throwTypeError("grow: ticks and dt must be numbers");
    const double ticks = ev::toDouble(args[1]);
    const double dt = ev::toDouble(args[2]);
    if (!(ticks >= 0.0 && ticks <= 4294967295.0) || ticks != std::floor(ticks))
        return ev::throwRangeError("grow: ticks must be an integer >= 0");
    if (!(dt >= 0.0 && dt <= 3.4e38))
        return ev::throwRangeError("grow: dt must be a finite number >= 0");
    std::string dir;
    if (args.size() > 3 && ev::isString(args[3])) dir = ev::toUtf8(args[3]);
    if (!dir.empty() && ev::accessGateActive()) {
        namespace fs = std::filesystem;
        fs::path p(std::u8string(dir.begin(), dir.end()));
        std::error_code ec;
        fs::path cur = fs::absolute(p, ec);
        if (ec) cur = p;
        for (int hop = 0; hop < 40; ++hop) {
            fs::path resolved;
            bool restarted = false;
            for (auto it = cur.begin(); it != cur.end(); ++it) {
                const fs::path& comp = *it;
                if (comp == "." || comp.empty()) continue;
                if (comp == "..") {
                    if (resolved.has_relative_path()) resolved = resolved.parent_path();
                    continue;
                }
                resolved /= comp;
                if (!resolved.has_relative_path()) continue;
                ec.clear();
                const fs::file_status st = fs::symlink_status(resolved, ec);
                if (!ec && fs::is_symlink(st)) {
                    const fs::path target = fs::read_symlink(resolved, ec);
                    if (!ec) {
                        fs::path next = target.is_absolute() ? target : (resolved.parent_path() / target);
                        ++it;
                        for (; it != cur.end(); ++it) next /= *it;
                        cur = std::move(next);
                        restarted = true;
                        break;
                    }
                }
            }
            if (!restarted) {
                cur = resolved.empty() ? cur : std::move(resolved);
                break;
            }
        }
        const std::u8string u8 = cur.lexically_normal().u8string();
        const std::string subject(u8.begin(), u8.end());
        if (std::string refused = ev::checkAccess(ev::AccessKind::Write, subject); !refused.empty()) {
            return ev::throwAccessError(refused, "EACCES", subject);
        }
        if (std::string refused = ev::checkAccess(ev::AccessKind::Read, subject); !refused.empty()) {
            return ev::throwAccessError(refused, "EACCES", subject);
        }
    }

    const auto t0 = std::chrono::steady_clock::now();
    const broflora::GrowResult r =
        broflora::growCached(*w->world, static_cast<uint32_t>(ticks), static_cast<float>(dt), dir);
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();

    char key[17];
    std::snprintf(key, sizeof(key), "%016llx", static_cast<unsigned long long>(r.key));
    ev::Persistent o(ev::createObject());
    o.set(ev::setProperty(o.get(), "cached", ev::fromBool(r.cached)));
    o.set(ev::setProperty(o.get(), "ms", ev::fromDouble(ms)));
    if (!dir.empty()) {
        Value k = ev::fromUtf8(key);
        o.set(ev::setProperty(o.get(), "key", k));
    }
    if (!r.error.empty()) {
        Value e = ev::fromUtf8(r.error);
        o.set(ev::setProperty(o.get(), "error", e));
    }
    return o.get();
}

Value jsPlantInfo(Value /*thisVal*/, std::span<const Value> args) {
    if (args.size() < 2) return ev::null();
    auto* w = getWrapper(args[0]);
    if (!w || !w->world) return ev::null();
    size_t plantIdx = 0;
    if (!plantIndexOf(args[1], *w->world, plantIdx)) return ev::null();
    const auto& p = w->world->plants[plantIdx];
    ev::Persistent o(ev::createObject());
    ev::Persistent orig(makeVec3(p.origin));
    o.set(ev::setProperty(o.get(), "origin", orig.get()));
    o.set(ev::setProperty(o.get(), "age", ev::fromDouble(p.age)));
    o.set(ev::setProperty(o.get(), "flowering", ev::fromBool(p.flowering)));
    o.set(ev::setProperty(o.get(), "senescing", ev::fromBool(p.senescing)));
    o.set(ev::setProperty(o.get(), "moduleCount", ev::fromDouble(static_cast<double>(p.modules.size()))));
    o.set(ev::setProperty(o.get(), "effectiveRootVigorMax", ev::fromDouble(p.effectiveRootVigorMax)));

    if (!p.modules.empty()) {
        o.set(ev::setProperty(o.get(), "rootVigor", ev::fromDouble(p.modules.front().vigor)));
        o.set(ev::setProperty(o.get(), "rootLight", ev::fromDouble(p.modules.front().light)));
    }

    ev::Persistent sp(speciesObject(p.species));
    o.set(ev::setProperty(o.get(), "species", sp.get()));

    return o.get();
}

Value jsSetClimate(Value /*thisVal*/, std::span<const Value> args) {
    if (args.empty()) return ev::undefined();
    auto* w = getWrapper(args[0]);
    if (w && w->world && args.size() >= 2 && ev::isObject(args[1])) {
        readClimateFields(args[1], w->world->climate);
    }
    return args[0];
}

Value jsSampleShadow(Value /*thisVal*/, std::span<const Value> args) {
    if (args.size() < 2) return ev::null();
    auto* w = getWrapper(args[0]);
    if (!w || !w->world) return ev::null();
    const auto& g = w->world->shadow;
    if (g.qg.empty() || g.width == 0 || g.height == 0 || g.depth == 0) return ev::null();

    bromath::Vec3 p{};
    if (!ev::isObject(args[1])) return ev::null();
    Rooted posV(args[1]);
    Value lenV = ev::getProperty(posV, "length");
    if (!ev::isNumber(lenV) || ev::toDouble(lenV) < 3.0) return ev::null();
    p.x = static_cast<float>(ev::toDouble(ev::getElement(posV, 0)));
    p.y = static_cast<float>(ev::toDouble(ev::getElement(posV, 1)));
    p.z = static_cast<float>(ev::toDouble(ev::getElement(posV, 2)));

    // The same cell the simulation's shadowCellOf picks, but range-checked
    // before the integer conversion: a far-away or NaN position has no int.
    if (!(g.cellSize > 0.0f)) return ev::null();
    const float fx = (p.x - g.origin.x) / g.cellSize;
    const float fy = (p.y - g.origin.y) / g.cellSize;
    const float fz = (p.z - g.origin.z) / g.cellSize;
    if (!(fx >= 0.0f && fx < static_cast<float>(g.width) &&
          fy >= 0.0f && fy < static_cast<float>(g.height) &&
          fz >= 0.0f && fz < static_cast<float>(g.depth))) {
        return ev::null();
    }
    const uint32_t idx = broflora::shadowIndex(g, static_cast<uint32_t>(fx),
                                               static_cast<uint32_t>(fy),
                                               static_cast<uint32_t>(fz));
    return ev::fromDouble(g.qg[idx]);
}

Value jsValidate(Value /*thisVal*/, std::span<const Value> args) {
    if (args.empty()) return ev::null();
    auto* w = getWrapper(args[0]);
    if (!w || !w->world) return ev::null();
    std::string err;
    if (broflora::validate(*w->world, &err)) return ev::null();
    return ev::fromUtf8(err);
}

Value jsSimTime(Value /*thisVal*/, std::span<const Value> args) {
    if (args.empty()) return ev::fromDouble(0.0);
    auto* w = getWrapper(args[0]);
    return ev::fromDouble(w && w->world ? w->world->simTime : 0.0);
}

Value jsPlantCount(Value /*thisVal*/, std::span<const Value> args) {
    if (args.empty()) return ev::fromDouble(0.0);
    auto* w = getWrapper(args[0]);
    return ev::fromDouble(w && w->world ? static_cast<double>(w->world->plants.size()) : 0.0);
}

Value jsPrototypeCount(Value /*thisVal*/, std::span<const Value> args) {
    if (args.empty()) return ev::fromDouble(0.0);
    auto* w = getWrapper(args[0]);
    return ev::fromDouble(w && w->world ? static_cast<double>(w->world->prototypes.size()) : 0.0);
}

Value jsModuleCount(Value /*thisVal*/, std::span<const Value> args) {
    if (args.empty()) return ev::fromDouble(0.0);
    auto* w = getWrapper(args[0]);
    if (!w || !w->world) return ev::fromDouble(0.0);
    size_t total = 0;
    for (const auto& p : w->world->plants) total += p.modules.size();
    return ev::fromDouble(static_cast<double>(total));
}

Value jsProtoStraight(Value /*thisVal*/, std::span<const Value> /*args*/) {
    return protoToSpec(broflora::straightModule());
}

Value jsProtoFork(Value /*thisVal*/, std::span<const Value> /*args*/) {
    return protoToSpec(broflora::forkModule());
}

Value jsProtoWhorl(Value /*thisVal*/, std::span<const Value> args) {
    uint32_t arms = 3;  // whorlModule clamps it to [2, 8]
    float spread = 0.55f;
    if (!optIntArg(args, 0, "bro.flora.prototypes.whorl: arms", 0.0, kMaxUint32, arms)) return ev::undefined();
    if (args.size() >= 2) finiteFloat(args[1], spread);
    return protoToSpec(broflora::whorlModule(arms, spread));
}

Value jsProtoMonopodial(Value /*thisVal*/, std::span<const Value> args) {
    uint32_t lateralBranches = 2;  // monopodialLeaderModule clamps it to [1, 4]
    float lateralSpread = 0.7f;
    if (!optIntArg(args, 0, "bro.flora.prototypes.monopodial: lateralBranches", 0.0, kMaxUint32, lateralBranches)) {
        return ev::undefined();
    }
    if (args.size() >= 2) finiteFloat(args[1], lateralSpread);
    return protoToSpec(broflora::monopodialLeaderModule(lateralBranches, lateralSpread));
}

Value jsProtoSympodial(Value /*thisVal*/, std::span<const Value> args) {
    float primarySpread = 0.3f;
    float lateralSpread = 0.7f;
    if (args.size() >= 1) finiteFloat(args[0], primarySpread);
    if (args.size() >= 2) finiteFloat(args[1], lateralSpread);
    return protoToSpec(broflora::sympodialForkModule(primarySpread, lateralSpread));
}

Value jsProtoHorizontalTier(Value /*thisVal*/, std::span<const Value> args) {
    uint32_t arms = 3;  // horizontalTierModule clamps it to [2, 8]
    float spread = 0.85f;
    if (!optIntArg(args, 0, "bro.flora.prototypes.horizontalTier: arms", 0.0, kMaxUint32, arms)) {
        return ev::undefined();
    }
    if (args.size() >= 2) finiteFloat(args[1], spread);
    return protoToSpec(broflora::horizontalTierModule(arms, spread));
}

Value jsProtoWeeping(Value /*thisVal*/, std::span<const Value> args) {
    float spread = 0.6f;
    float droop = 0.4f;
    if (args.size() >= 1) finiteFloat(args[0], spread);
    if (args.size() >= 2) finiteFloat(args[1], droop);
    return protoToSpec(broflora::weepingModule(spread, droop));
}

Value jsSetWind(Value /*thisVal*/, std::span<const Value> args) {
    if (args.size() >= 1) finiteDouble(args[0], s_windStrength);
    if (args.size() >= 2) finiteDouble(args[1], s_windDirX);
    if (args.size() >= 3) finiteDouble(args[2], s_windDirY);
    return ev::undefined();
}

Value jsWind(Value /*thisVal*/, std::span<const Value> args) {
    if (args.empty()) {
        ev::Persistent o(ev::createObject());
        o.set(ev::setProperty(o.get(), "strength", ev::fromDouble(s_windStrength)));
        o.set(ev::setProperty(o.get(), "dirX", ev::fromDouble(s_windDirX)));
        o.set(ev::setProperty(o.get(), "dirY", ev::fromDouble(s_windDirY)));
        return o.get();
    }
    if (args.size() >= 1) finiteDouble(args[0], s_windStrength);
    if (args.size() >= 2) finiteDouble(args[1], s_windDirX);
    if (args.size() >= 3) finiteDouble(args[2], s_windDirY);
    return ev::undefined();
}

Value jsSetDensity(Value /*thisVal*/, std::span<const Value> args) {
    if (args.size() >= 1) finiteDouble(args[0], s_density);
    return ev::undefined();
}

Value jsDensity(Value /*thisVal*/, std::span<const Value> args) {
    if (args.empty()) {
        return ev::fromDouble(s_density);
    }
    if (args.size() >= 1) finiteDouble(args[0], s_density);
    return ev::undefined();
}

// swayTransforms(base, out, windFactor = 1): write `base` (a Float32Array of
// 16-float instance matrices) into `out`, bent by the global wind scaled by
// windFactor. The placement batches' per-update pass, so an instanced batch
// sways exactly as emitFoliageTransforms / emitSegmentTransforms do.
Value jsSwayTransforms(Value /*thisVal*/, std::span<const Value> args) {
    if (args.size() < 2) return ev::throwTypeError("swayTransforms: base and out are required");
    double factor = 1.0;
    if (args.size() >= 3) finiteDouble(args[2], factor);

    const ev::TypedArrayInfo bi = ev::typedArrayInfo(args[0]);
    if (!bi || bi.elementKind != ev::elements::Float32) {
        return ev::throwTypeError("swayTransforms: base must be a Float32Array");
    }
    const ev::TypedArrayInfo oi = ev::typedArrayInfo(args[1]);
    if (!oi || oi.elementKind != ev::elements::Float32) {
        return ev::throwTypeError("swayTransforms: out must be a Float32Array");
    }
    if (oi.elementCount < bi.elementCount) {
        return ev::throwRangeError("swayTransforms: out is shorter than base");
    }
    if (bi.elementCount > 0) {
        if (oi.data != bi.data) {
            std::memcpy(oi.data, bi.data, bi.elementCount * sizeof(float));
        }
        const size_t count = bi.elementCount / 16;
        applyWindToTransforms(reinterpret_cast<float*>(oi.data), count,
                              s_windTime, s_windStrength * factor, s_windDirX, s_windDirY);
    }
    return ev::undefined();
}

void fastUpdate(double dt) noexcept {
    if (std::isfinite(dt)) s_windTime += dt;
}

void fastClear() noexcept {
    clearGlobalWind();
}

} // namespace

void registerFloraNativeHelpers() {
    ev::Persistent nativeObj(ev::createObject());

    ev::bindNamespace(nativeObj.get(), "__bro_flora_native")
        .rawFn("createWorld", 1, &jsCreateWorld)
        .rawFn("addPrototype", 2, &jsAddPrototype)
        .rawFn("addVoronoiSite", 5, &jsAddVoronoiSite)
        .rawFn("addPlant", 2, &jsAddPlant)
        .rawFn("speciesPresets", 0, &jsSpeciesPresets)
        .rawFn("addSpecies", 2, &jsAddSpecies)
        .rawFn("plantSpecies", 3, &jsPlantSpecies)
        .rawFn("removePlant", 2, &jsRemovePlant)
        .rawFn("step", 2, &jsStep)
        .rawFn("grow", 4, &jsGrow)
        .rawFn("plantInfo", 2, &jsPlantInfo)
        .rawFn("setClimate", 2, &jsSetClimate)
        .rawFn("sampleShadow", 2, &jsSampleShadow)
        .rawFn("validate", 1, &jsValidate)
        .rawFn("simTime", 1, &jsSimTime)
        .rawFn("plantCount", 1, &jsPlantCount)
        .rawFn("prototypeCount", 1, &jsPrototypeCount)
        .rawFn("moduleCount", 1, &jsModuleCount)
        .rawFn("protoStraight", 0, &jsProtoStraight)
        .rawFn("protoFork", 0, &jsProtoFork)
        .rawFn("protoWhorl", 2, &jsProtoWhorl)
        .rawFn("protoMonopodial", 2, &jsProtoMonopodial)
        .rawFn("protoSympodial", 2, &jsProtoSympodial)
        .rawFn("protoHorizontalTier", 2, &jsProtoHorizontalTier)
        .rawFn("protoWeeping", 2, &jsProtoWeeping)
        .rawFn("emitMesh", 2, &jsEmitMesh)
        .rawFn("emitSegments", 1, &jsEmitSegments)
        .rawFn("emitFoliage", 1, &jsEmitFoliage)
        .rawFn("emitBloomAnchors", 1, &jsEmitBloomAnchors)
        .rawFn("emitPlantMesh", 3, &jsEmitPlantMesh)
        .rawFn("emitPlantSegments", 2, &jsEmitPlantSegments)
        .rawFn("emitPlantFoliage", 2, &jsEmitPlantFoliage)
        .rawFn("emitPlantBloomAnchors", 2, &jsEmitPlantBloomAnchors)
        .rawFn("emitFoliageTransforms", 2, &jsEmitFoliageTransforms)
        .rawFn("emitSegmentTransforms", 1, &jsEmitSegmentTransforms)
        .rawFn("emitScatterSegments", 2, &jsEmitScatterSegments)
        .rawFn("emitBranchTubes", 2, &jsEmitBranchTubes)
        .rawFn("emitFoliageVegetation", 2, &jsEmitFoliageVegetation)
        .rawFn("emitSegmentVegetation", 1, &jsEmitSegmentVegetation)
        .rawFn("emitClumps", 2, &jsEmitClumps)
        .rawFn("emitFoliageMesh", 3, &jsEmitFoliageMesh)
        .rawFn("emitBloomMesh", 4, &jsEmitBloomMesh)
        .rawFn("emitPlantFoliageMesh", 4, &jsEmitPlantFoliageMesh)
        .rawFn("leafCluster", 2, &jsLeafCluster)
        .rawFn("emitPlantSdfMesh", 3, &jsEmitPlantSdfMesh)
        .rawFn("emitWorldSdfMesh", 2, &jsEmitWorldSdfMesh)
        .rawFn("setWind", 3, &jsSetWind)
        .rawFn("wind", 3, &jsWind)
        .rawFn("setDensity", 1, &jsSetDensity)
        .rawFn("density", 1, &jsDensity)
        .rawFn("swayTransforms", 3, &jsSwayTransforms)
        .fn<&fastUpdate>("update")
        .fn<&fastClear>("clear");

    auto g = ev::globalValue("globalThis");
    if (g.found && ev::isObject(g.value)) {
        ev::setProperty(g.value, "__bro_flora_native", nativeObj.get());
    }
    ev::registerGlobal("__bro_flora_native", nativeObj.get());
}

} // namespace broflora::api
