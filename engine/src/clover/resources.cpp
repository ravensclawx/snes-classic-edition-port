#include <algorithm>
#include "clover/resources.h"

#include <cstdio>
#include <fstream>
#include <sstream>

namespace oc::clover {

static bool slurp(const std::string& path, std::string& out) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    std::stringstream ss;
    ss << f.rdbuf();
    out = ss.str();
    return true;
}

bool Resources::open(const std::string& bootappDir, Renderer* gfx) {
    gfx_ = gfx;
    root_ = bootappDir + "/resources";
    std::string text;
    if (!slurp(bootappDir + "/dependencies.json", text)) {
        std::fprintf(stderr, "[res] cannot read %s/dependencies.json\n", bootappDir.c_str());
        return false;
    }
    json j = json::parse(text);
    for (auto& r : j["resources"]) {
        std::string id = r["id"].get<std::string>();
        db_[id] = std::move(r);
    }
    std::printf("[res] %zu resources\n", db_.size());
    return true;
}

const json* Resources::find(const std::string& id) const {
    auto it = db_.find(id);
    return it == db_.end() ? nullptr : &it->second;
}

std::string Resources::type(const std::string& id) const {
    const json* r = find(id);
    return r ? r->value("type", "") : "";
}

std::string Resources::pathOf(const std::string& id) const {
    const json* r = find(id);
    if (!r) return "";
    if (r->contains("hostPath")) return (*r)["hostPath"].get<std::string>();
    if (r->contains("path")) return filePath((*r)["path"].get<std::string>());
    return "";
}

bool Resources::readFile(const std::string& resPath, std::string& out) const {
    return slurp(root_ + resPath, out);
}

bool Resources::renderTargetSize(const std::string& id, uint32_t& w, uint32_t& h) const {
    if (type(id) != "RenderTargetResource") return false;
    std::string text;
    if (!slurp(pathOf(id), text)) return false;
    json j = json::parse(text, nullptr, false);
    if (!j.is_object()) return false;
    w = j.value("width", 0u);
    h = j.value("height", 0u);
    return w && h;
}

TextureId Resources::texture(const std::string& imageId, bool nearest) {
    std::string key = imageId + (nearest ? "#n" : "");
    if (auto it = textures_.find(key); it != textures_.end()) return it->second;
    TextureId t = 0;
    std::string path = pathOf(imageId);
    if (uint32_t w, h; gfx_ && renderTargetSize(imageId, w, h)) {
        // One target per resource, whichever filter is asked for.
        if (auto it = textures_.find(imageId); it != textures_.end()) return textures_[key] = it->second;
        t = gfx_->createRenderTarget(w, h, true);
        textures_[imageId] = t;
    } else if (!path.empty() && gfx_) {
        std::string err;
        t = gfx_->loadTexture(path, nearest, &err);
        if (!t) {
            std::fprintf(stderr, "[res] texture %s: %s\n", imageId.c_str(), err.c_str());
            failed_[imageId] = true;
        }
    } else {
        std::fprintf(stderr, "[res] unknown image %s\n", imageId.c_str());
        failed_[imageId] = true;
    }
    textures_[key] = t;
    return t;
}

void Resources::registerHost(const std::string& id, const std::string& type, const std::string& hostPath) {
    db_[id] = json{{"id", id}, {"type", type}, {"hostPath", hostPath}};
}

const SpriteFrame* Resources::sprite(const std::string& spriteId) {
    if (auto it = sprites_.find(spriteId); it != sprites_.end()) return &it->second;
    const json* r = find(spriteId);
    if (!r || (*r)["type"] != "SpriteResource") return nullptr;
    json d;
    if (r->contains("content")) {
        const json& c = (*r)["content"];
        d = c.is_string() ? json::parse(c.get<std::string>(), nullptr, false) : c;
    }
    if (!d.is_object()) return nullptr;
    SpriteFrame f;
    f.texId = d.value("textureId", "");
    f.tex = texture(f.texId, d.value("nearest", true));
    textureSize(f.tex, f.texW, f.texH);
    if (d.contains("textureFrame")) {
        f.x = d["textureFrame"][0].get<float>();
        f.y = d["textureFrame"][1].get<float>();
        f.w = d["textureFrame"][2].get<float>();
        f.h = d["textureFrame"][3].get<float>();
    } else {
        f.w = (float)f.texW;
        f.h = (float)f.texH;
    }
    if (d.contains("pivot")) {
        f.pivotX = d["pivot"][0].get<float>();
        f.pivotY = d["pivot"][1].get<float>();
    } else {
        f.pivotX = f.w / 2;
        f.pivotY = f.h / 2;
    }
    return &(sprites_[spriteId] = f);
}

std::string Resources::spriteForImage(const std::string& imageId) {
    std::string id = imageId + "#sprite";
    if (!find(id))
        db_[id] = json{{"id", id}, {"type", "SpriteResource"},
                       {"content", json{{"textureId", imageId}, {"nearest", false}}}};
    return id;
}

const SpriteAnimation* Resources::animation(const std::string& animId) {
    if (auto it = anims_.find(animId); it != anims_.end()) return &it->second;
    std::string path = pathOf(animId);
    std::string text;
    if (path.empty() || !slurp(path, text)) return nullptr;
    const json doc = json::parse(text, nullptr, false);
    if (!doc.is_object() || !doc.contains("frames")) return nullptr;
    // Frames name sprites inside the sheet "sheet_<textureId>"; the sprite
    // resource ids are "<textureId>.<name>".
    std::string sheet = doc.value("sprite_sheet", "");
    std::string prefix = sheet.rfind("sheet_", 0) == 0 ? sheet.substr(6) + "." : "";
    SpriteAnimation a;
    for (auto& fr : doc["frames"]) {
        a.frames.push_back({fr[0].get<float>(), prefix + fr[1].get<std::string>()});
        a.totalMs += fr[0].get<float>();
    }
    return &(anims_[animId] = std::move(a));
}

const json* Resources::sceneByPath(const std::string& hostPath) {
    if (auto it = scenes_.find(hostPath); it != scenes_.end()) return &it->second;
    std::string text;
    if (!slurp(hostPath, text)) {
        std::fprintf(stderr, "[res] missing scene %s\n", hostPath.c_str());
        return nullptr;
    }
    return &(scenes_[hostPath] = json::parse(text));
}

float SceneAnimation::Track::eval(float t) const {
    const Key& k = at(t);
    size_t i = &k - keys.data();
    if (k.interp == 0) return k.v[0];
    float t1 = i + 1 < keys.size() ? keys[i + 1].t : k.t;
    float d = t1 - k.t;
    float s = d > 0 ? std::clamp((t - k.t) / d, 0.0f, 1.0f) : 1.0f;
    if (k.interp == 1) return k.v[0] + (k.v[1] - k.v[0]) * s;
    float s2 = s * s, s3 = s2 * s;
    return (2 * s3 - 3 * s2 + 1) * k.v[0] + (s3 - 2 * s2 + s) * d * k.v[2] + (-2 * s3 + 3 * s2) * k.v[1] +
           (s3 - s2) * d * k.v[3];
}

const SceneAnimation::Key& SceneAnimation::Track::at(float t) const {
    size_t i = 0;
    while (i + 1 < keys.size() && keys[i + 1].t <= t) ++i;
    return keys[i];
}

const SceneAnimation* Resources::sceneAnimation(const std::string& id) {
    if (auto it = sceneAnims_.find(id); it != sceneAnims_.end()) return &it->second;
    if (type(id) != "SceneAnimation") return nullptr;
    std::string text;
    if (!slurp(pathOf(id), text)) return nullptr;
    json doc = json::parse(text, nullptr, false);
    if (!doc.is_object()) return nullptr;
    SceneAnimation a;
    a.duration = doc.value("duration", 0.0f);
    for (auto& tj : doc.value("animations", json::array())) {
        SceneAnimation::Track tr;
        for (auto& p : tj.value("worldNodePath", json::array())) tr.path.push_back(p.get<std::string>());
        tr.prop = tj.value("propertyId", "");
        tr.compType = tj.value("componentType", "");
        std::string ty = tj.value("type", "float");
        tr.kind = ty == "bool" ? 1 : ty == "resource" ? 2 : 0;
        for (auto& kj : tj.value("keyCurves", json::array())) {
            SceneAnimation::Key k;
            k.t = kj.value("time", 0.0f);
            std::string in = kj.value("interp", "");
            k.interp = in == "linear" ? 1 : in == "hermite" ? 2 : 0;
            const json& v = kj["value"];
            if (v.is_array()) {
                for (size_t i = 0; i < v.size() && i < 4; ++i) k.v[i] = v[i].get<float>();
            } else if (v.is_boolean()) {
                k.b = v.get<bool>();
            } else if (v.is_number()) {
                k.v[0] = v.get<float>();
            } else if (v.is_string()) {
                k.res = v.get<std::string>();
            }
            tr.keys.push_back(std::move(k));
        }
        if (!tr.keys.empty()) a.tracks.push_back(std::move(tr));
    }
    return &(sceneAnims_[id] = std::move(a));
}

const json* Resources::scene(const std::string& sceneId) {
    const json* r = find(sceneId);
    if (!r || (*r)["type"] != "Scene") return nullptr;
    return sceneByPath(pathOf(sceneId));
}

}  // namespace oc::clover
