#include "clover/scene.h"

#include <cstdio>

namespace oc::clover {

Affine Affine::fromJson(const json& j) {
    if (!j.is_array() || j.size() != 6) return {};
    return {j[0].get<float>(), j[1].get<float>(), j[2].get<float>(),
            j[3].get<float>(), j[4].get<float>(), j[5].get<float>()};
}

Affine Affine::inverse() const {
    float det = a * d - b * c;
    if (std::fabs(det) < 1e-12f) return {};
    float ia = d / det, ib = -b / det, ic = -c / det, id = a / det;
    return {ia, ib, -(ia * tx + ib * ty), ic, id, -(ic * tx + id * ty)};
}

Affine Affine::compose(float x, float y, float rot, float sx, float sy) {
    float cs = std::cos(rot), sn = std::sin(rot);
    return {cs * sx, -sn * sy, x, sn * sx, cs * sy, y};
}

void Node::getTRS(float& rot, float& sx, float& sy) const {
    if (trsSet) {
        Affine m = Affine::compose(0, 0, trsRot, trsSx, trsSy);
        if (std::fabs(m.a - local.a) < 1e-4f && std::fabs(m.b - local.b) < 1e-4f &&
            std::fabs(m.c - local.c) < 1e-4f && std::fabs(m.d - local.d) < 1e-4f) {
            rot = trsRot, sx = trsSx, sy = trsSy;
            return;
        }
    }
    // A plain matrix: read a negative determinant as a flipped x.
    float det = local.a * local.d - local.b * local.c;
    sy = local.scaleY();
    sx = det < 0 ? -local.scaleX() : local.scaleX();
    rot = det < 0 ? std::atan2(-local.c, -local.a) : local.rotation();
}

void Node::setTRS(float rot, float sx, float sy) {
    local = Affine::compose(local.tx, local.ty, rot, sx, sy);
    trsRot = rot, trsSx = sx, trsSy = sy, trsSet = true;
}

static const char* kCompNames[] = {"SpriteComponent", "AnimatedSpriteComponent", "TextureComponent",
                                   "LabelComponent",  "SoundComponent",          "ClickableComponent",
                                   "CameraComponent", "ScriptComponent",         "AnimatorComponent",
                                   "Component"};

const char* compTypeName(CompType t) { return kCompNames[(int)t]; }

CompType compTypeFromName(const std::string& s) {
    for (int i = 0; i < (int)CompType::Unknown; ++i)
        if (s == kCompNames[i]) return (CompType)i;
    return CompType::Unknown;
}

Node* Node::childByName(const std::string& n) const {
    for (auto& c : children)
        if (c->name == n) return c.get();
    return nullptr;
}

Component* Node::component(CompType t, size_t nth) const {
    for (auto& c : components)
        if (c->type == t && nth-- == 0) return c.get();
    return nullptr;
}

uint32_t Registry::add(Object* o) {
    o->handle = next_++;
    objects_[o->handle] = o;
    return o->handle;
}

void Registry::remove(Object* o) {
    objects_.erase(o->handle);
    o->dead = true;
}

static Color colorFrom(const json& j, Color def = {}) {
    if (!j.is_array() || j.size() < 3) return def;
    return {j[0].get<float>(), j[1].get<float>(), j[2].get<float>(),
            j.size() > 3 ? j[3].get<float>() : 1.0f};
}

template <class T>
static T val(const json& j, const char* k, T def) {
    auto it = j.find(k);
    if (it == j.end() || it->is_null()) return def;
    try {
        return it->get<T>();
    } catch (...) {
        return def;
    }
}

static void readVisual(VisualComp& v, const json& j) {
    v.color = colorFrom(j.value("color", json()));
    v.layer = val(j, "layer", 0);
    v.visible = val(j, "visible", true);
    v.hFlip = val(j, "hFlip", false);
    v.vFlip = val(j, "vFlip", false);
    // NES Classic scenes: magFilterMode 0 = nearest (pixel art), 1 = linear.
    if (j.contains("magFilterMode") && j["magFilterMode"].is_number()) v.nearest = j["magFilterMode"].get<int>() == 0;
    else v.nearest = val<std::string>(j, "magFilterMode", "") == "FILTER_NEAREST";
    v.material = val<std::string>(j, "material", "");
    v.blendMode = val(j, "blendMode", 0);
}

std::unique_ptr<Component> makeComponent(const json& j) {
    CompType t = compTypeFromName(val<std::string>(j, "type", ""));
    std::unique_ptr<Component> c;
    switch (t) {
    case CompType::Sprite: {
        auto s = std::make_unique<SpriteComp>();
        readVisual(*s, j);
        s->spriteId = val<std::string>(j, "spriteId", "");
        if (j.contains("size") && j["size"].is_array()) {
            s->hasSize = true;
            s->w = j["size"][0].get<float>();
            s->h = j["size"][1].get<float>();
        }
        c = std::move(s);
        break;
    }
    case CompType::Texture: {
        auto s = std::make_unique<TextureComp>();
        readVisual(*s, j);
        s->textureId = val<std::string>(j, "textureId", "");
        s->wrapU = std::min(val(j, "horizontalWrapMode", 0), 2);
        s->wrapV = std::min(val(j, "verticalWrapMode", 0), 2);
        if (j.contains("size") && j["size"].is_array()) {
            s->w = j["size"][0].get<float>();
            s->h = j["size"][1].get<float>();
        }
        if (j.contains("pivot") && j["pivot"].is_array()) {
            s->pivotX = j["pivot"][0].get<float>();
            s->pivotY = j["pivot"][1].get<float>();
        }
        if (j.contains("uvOffset") && j["uvOffset"].is_array()) {
            s->uvOffX = j["uvOffset"][0].get<float>();
            s->uvOffY = j["uvOffset"][1].get<float>();
        }
        if (j.contains("uvRepeat") && j["uvRepeat"].is_array()) {
            s->uvRepX = j["uvRepeat"][0].get<float>();
            s->uvRepY = j["uvRepeat"][1].get<float>();
        }
        c = std::move(s);
        break;
    }
    case CompType::AnimatedSprite: {
        auto s = std::make_unique<AnimSpriteComp>();
        readVisual(*s, j);
        s->playing = true;
        s->animationId = val<std::string>(j, "animation", "");
        s->looped = val(j, "looped", true);
        c = std::move(s);
        break;
    }
    case CompType::Label: {
        auto s = std::make_unique<LabelComp>();
        readVisual(*s, j);
        s->text = val<std::string>(j, "text", "");
        if (!s->text.empty() && s->text[0] == '@') {
            s->stringId = s->text.substr(1);
            s->text.clear();
        }
        s->fontResource = val<std::string>(j, "fontResource", "");
        s->alignment = val<std::string>(j, "alignment", "");
        s->hAnchor = val<std::string>(j, "horizontalAnchor", "");
        s->vAnchor = val<std::string>(j, "verticalAnchor", "");
        s->wordWrap = val(j, "wordWrap", false);
        s->wrapWidth = val(j, "wrapWidth", 0.0f);
        s->hasShadow = val(j, "has_shadow", false);
        s->shadowColor = colorFrom(j.value("shadowcolor", json()), {0, 0, 0, 1});
        s->shadowX = val(j, "shadowoffsetx", 0.0f);
        s->shadowY = val(j, "shadowoffsety", 0.0f);
        s->gradTop = colorFrom(j.value("gradientcolortop", json()));
        s->gradBottom = colorFrom(j.value("gradientcolorbottom", json()));
        s->monospaced = val(j, "monospaced", false);
        c = std::move(s);
        break;
    }
    case CompType::Sound: {
        auto s = std::make_unique<SoundComp>();
        s->soundId = val<std::string>(j, "soundId", "");
        s->volume = val(j, "volume", 1.0f);
        s->pitch = val(j, "pitch", 1.0f);
        s->pan = val(j, "pan", 0.0f);
        s->loop = val(j, "loop", false);
        s->autoPlay = val(j, "autoPlay", false);
        s->stopWhenDisabled = val(j, "stopWhenDisabled", false);
        s->priority = val(j, "priority", 128);
        c = std::move(s);
        break;
    }
    case CompType::Clickable: {
        auto s = std::make_unique<ClickableComp>();
        const json& sh = j.value("shape", json::object());
        s->boxW = val(sh, "width", 0.0f);
        s->boxH = val(sh, "height", 0.0f);
        if (j.contains("center") && j["center"].is_array()) {
            s->cx = j["center"][0].get<float>();
            s->cy = j["center"][1].get<float>();
        }
        c = std::move(s);
        break;
    }
    case CompType::Camera: {
        auto s = std::make_unique<CameraComp>();
        s->clearColor = colorFrom(j.value("clearColor", json()), {0, 0, 0, 1});
        s->clearScreen = val(j, "clearScreen", true);
        s->order = val(j, "order", 0);
        s->targetView = val<std::string>(j, "targetView", "");
        s->categoryMask = (uint32_t)val<double>(j, "categoryMask", 4294967295.0);
        s->targetScreen = val(j, "targetScreen", 0);
        s->renderTarget = val<std::string>(j, "renderTarget", "");
        c = std::move(s);
        break;
    }
    case CompType::Animator: {
        auto s = std::make_unique<AnimatorComp>();
        s->animationId = val<std::string>(j, "animation", "");
        s->looped = val(j, "looped", true);
        s->speed = val(j, "speed", 1.0f);
        s->time = val(j, "time", 0.0);
        c = std::move(s);
        break;
    }
    default:
        c = std::make_unique<Component>();
        break;
    }
    c->type = t;
    c->id = val<std::string>(j, "id", "");
    c->scriptType = val<std::string>(j, "scriptType", compTypeName(t));
    c->enabled = val(j, "enabled", true);
    c->properties = j.value("properties", json::object());
    c->data = j;
    return c;
}

static std::unique_ptr<Node> makeNode(const json& j, Node* parent, Instance& inst, Registry& reg) {
    auto n = std::make_unique<Node>();
    n->parent = parent;
    n->id = val<std::string>(j, "id", "");
    n->name = val<std::string>(j, "name", "");
    n->scriptType = val<std::string>(j, "scriptType", "WorldNode");
    n->local = Affine::fromJson(j.value("transform", json()));
    n->color = colorFrom(j.value("color", json()));
    n->zIndex = val(j, "zIndex", 0);
    n->category = (uint32_t)val(j, "category", 0);
    n->enabled = val(j, "enabled", true);
    n->visible = val(j, "visible", true);
    n->properties = j.value("properties", json::object());
    reg.add(n.get());
    if (!n->id.empty()) inst.byId[n->id] = n.get();
    for (const auto& cj : j.value("components", json::array())) {
        auto c = makeComponent(cj);
        c->owner = n.get();
        reg.add(c.get());
        if (!c->id.empty()) inst.byId[c->id] = c.get();
        n->components.push_back(std::move(c));
    }
    for (const auto& ch : j.value("children", json::array()))
        n->children.push_back(makeNode(ch, n.get(), inst, reg));
    return n;
}

Instance instantiate(const json& scene, Registry& reg) {
    Instance inst;
    inst.root = makeNode(scene.at("rootWorldNode"), nullptr, inst, reg);
    return inst;
}

void destroyTree(Node* n, Registry& reg) {
    for (auto& c : n->children) destroyTree(c.get(), reg);
    for (auto& c : n->components) reg.remove(c.get());
    reg.remove(n);
}

}  // namespace oc::clover
