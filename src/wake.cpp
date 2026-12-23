// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Saruzoru

#include "wake.h"

#include "flight.h"

namespace df::wake {
namespace {
struct Live {
    RE::NiPointer<RE::BSTempEffectParticle> fx;
    Decal d;
    double born = 0.0;
    double readyAt = 0.0;
    bool prepared = false;
    RE::BSEffectShaderProperty* prop = nullptr;
};

auto& g_live = *new std::vector<Live>();
int g_logged = 0;

RE::BSGeometry* FirstGeometry(RE::NiAVObject* o, int depth = 0) {
    if (!o || depth > 4) return nullptr;
    if (auto* g = o->AsGeometry()) return g;
    if (auto* n = o->AsNode()) {
        for (auto& ch : n->GetChildren()) {
            if (auto* g = FirstGeometry(ch.get(), depth + 1)) return g;
        }
    }
    return nullptr;
}

RE::NiMatrix3 RotZ(float a) {
    RE::NiMatrix3 m{};
    const float c = std::cos(a), s = std::sin(a);
    m.entry[0][0] = c;  m.entry[0][1] = -s; m.entry[0][2] = 0.0f;
    m.entry[1][0] = s;  m.entry[1][1] = c;  m.entry[1][2] = 0.0f;
    m.entry[2][0] = 0.0f; m.entry[2][1] = 0.0f; m.entry[2][2] = 1.0f;
    return m;
}

RE::NiMatrix3 Transposed(const RE::NiMatrix3& m) {
    RE::NiMatrix3 t{};
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) t.entry[i][j] = m.entry[j][i];
    return t;
}

RE::NiMatrix3 Mul(const RE::NiMatrix3& a, const RE::NiMatrix3& b) {
    RE::NiMatrix3 r{};
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) r.entry[i][j] = a.entry[i][0] * b.entry[0][j] + a.entry[i][1] * b.entry[1][j] + a.entry[i][2] * b.entry[2][j];
    return r;
}

RE::NiPoint3 Apply(const RE::NiMatrix3& m, const RE::NiPoint3& v) {
    return {m.entry[0][0] * v.x + m.entry[0][1] * v.y + m.entry[0][2] * v.z, m.entry[1][0] * v.x + m.entry[1][1] * v.y + m.entry[1][2] * v.z,
            m.entry[2][0] * v.x + m.entry[2][1] * v.y + m.entry[2][2] * v.z};
}

}

void Add(RE::BSTempEffectParticle* a_fx, const Decal& a_decal) {
    if (!a_fx) return;
    if (g_live.size() > 1000) return;
    Live l;
    l.fx = RE::NiPointer<RE::BSTempEffectParticle>(a_fx);
    l.d = a_decal;
    l.born = FxClock();
    g_live.push_back(std::move(l));
}

std::size_t Count() { return g_live.size(); }

void Update() {
    if (g_live.empty()) return;
    const double now = FxClock();
    RE::NiUpdateData ud{};
    std::size_t w = 0;
    for (std::size_t i = 0; i < g_live.size(); ++i) {
        Live& l = g_live[i];
        const float age = static_cast<float>(now - l.born);

        const float life = l.prepared ? static_cast<float>(now - l.readyAt) : 0.0f;
        if (!l.fx || life >= l.d.life || (!l.prepared && age > 3.0f)) {
            if (l.fx) l.fx->lifetime = l.fx->age;
            continue;
        }

        auto* obj = l.fx->particleObject.get();
        const bool cloned = obj && obj->parent && (!l.fx->cloneTask || age > 0.5f);
        if (!l.prepared && !cloned) obj = nullptr;
        if (obj) {
            if (!l.prepared) {
                l.prepared = true;
                l.readyAt = now;
                if (auto* geom = FirstGeometry(obj)) {
                    l.prop = netimmerse_cast<RE::BSEffectShaderProperty*>(geom->GetGeometryRuntimeData().shaderProperty.get());

                    if (l.prop && l.prop->material) {
                        l.prop->SetMaterial(l.prop->material, true);

                        if (l.prop->material) static_cast<RE::BSEffectShaderMaterial*>(l.prop->material)->softFalloffDepth = 10.0f;
                    }
                }
                if (g_logged < 2) {
                    ++g_logged;
                    spdlog::info("Wake decal ready: {} (own material {}, parent '{}')", obj->name.c_str(), l.prop && l.prop->material ? "yes" : "NO",
                                 obj->parent ? obj->parent->name.c_str() : "-");
                }
            }
            const float sinceReady = static_cast<float>(now - l.readyAt);
            const float t = clampf(sinceReady / l.d.life, 0.0f, 1.0f);
            const float grow = 1.0f - (1.0f - t) * (1.0f - t);
            const float scale = l.d.size0 + (l.d.size1 - l.d.size0) * grow;
            const RE::NiPoint3 want = l.d.pos + l.d.vel * age;
            const RE::NiMatrix3 rot = RotZ(l.d.yaw);
            if (auto* par = obj->parent) {
                const float ps = std::fabs(par->world.scale) > 1e-4f ? par->world.scale : 1.0f;
                const RE::NiMatrix3 pt = Transposed(par->world.rotate);
                obj->local.translate = Apply(pt, want - par->world.translate) / ps;
                obj->local.rotate = Mul(pt, rot);
                obj->local.scale = scale / ps;
            } else {
                obj->local.translate = want;
                obj->local.rotate = rot;
                obj->local.scale = scale;
            }
            if (l.prop && l.prop->material) {
                const float fadeIn = clampf(sinceReady / 0.15f, 0.0f, 1.0f);

                const float u = clampf((t - 0.15f) / 0.85f, 0.0f, 1.0f);
                const float fadeOut = (1.0f - u) * (1.0f - u);
                static_cast<RE::BSEffectShaderMaterial*>(l.prop->material)->baseColor.alpha = l.d.alpha * fadeIn * fadeOut;
            }
            obj->Update(ud);
        }
        if (w != i) g_live[w] = std::move(l);
        ++w;
    }
    g_live.resize(w);
}

}
