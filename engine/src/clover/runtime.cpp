#include "clover/runtime.h"

#include "clover/bind.h"
#include "clover/require.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace fs = std::filesystem;

namespace oc::clover {

using json = nlohmann::json;

const char* regionFolder(int region) {
    switch (region) {
    case 2: return "eur";
    case 4: return "jpn";
    default: return "usa";
    }
}

static int traceback(lua_State* L) {
    lua_getglobal(L, "debug");
    lua_getfield(L, -1, "traceback");
    lua_pushvalue(L, 1);
    lua_pushinteger(L, 2);
    lua_call(L, 2, 1);
    return 1;
}

static bool slurp(const std::string& path, std::string& out) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    std::stringstream ss;
    ss << f.rdbuf();
    out = ss.str();
    return true;
}

Runtime::~Runtime() {
    // Lua tables hold handles only; close the VM before the tree goes.
    if (L_) lua_close(L_);
    L_ = active_ = nullptr;
    audio_.stopAll();
}

// ---------------------------------------------------------------- boot

bool Runtime::runChunk(const std::string& code, const std::string& name) {
    lua_pushcfunction(L_, traceback);
    if (luaL_loadbuffer(L_, code.data(), code.size(), name.c_str()) != 0 || lua_pcall(L_, 0, 0, -2) != 0) {
        std::fprintf(stderr, "[lua] %s: %s\n", name.c_str(), lua_tostring(L_, -1));
        lua_pop(L_, 2);
        return false;
    }
    lua_pop(L_, 1);
    return true;
}

bool Runtime::boot(const BootConfig& cfg) {
    cfg_ = cfg;
    {
        std::error_code ec;
        fs::create_directories(cfg.saveDir, ec);
    }
    if (!res_.open(cfg.bootappDir, &gfx_)) return false;
    sceneRenderer_.setLabelSource(this);

    std::string initText;
    if (!slurp(cfg.bootappDir + "/init.json", initText)) {
        std::fprintf(stderr, "[clover] no init.json in %s\n", cfg.bootappDir.c_str());
        return false;
    }
    json init = json::parse(initText);
    localizationRoot_ = init.value("localizationRootPath", "strings");
    localizationFile_ = init.value("localizationStringFilePath", "strings.json");
    for (auto& f : init.value("localePathFormats", json::array())) localeFormats_.push_back(f.get<std::string>());
    setLocale(cfg.language, cfg.region);

    L_ = luaL_newstate();
    luaL_openlibs(L_);
    luaJIT_setmode(L_, 0, LUAJIT_MODE_ENGINE | LUAJIT_MODE_ON);
    setRuntime(L_, this);
    installRequire(L_, cfg.scriptRoot.empty() ? res_.root() : cfg.scriptRoot);
    registerApi();

    // 0. Globals from the command line (MCP's menu.lua, suspension paths...).
    for (size_t i = 0; i < cfg.scripts.size(); ++i) runChunk(cfg.scripts[i], "=--script" + std::to_string(i));
    for (auto& f : cfg.scriptFiles) {
        std::string code;
        if (slurp(f, code)) runChunk(code, "@" + f);
        else std::fprintf(stderr, "[clover] --script-file %s: not found\n", f.c_str());
    }

    // 1. init.json scripts, in order, through require's cache.
    int failed = 0;
    for (auto& s : init["luaScripts"]) {
        lua_pushcfunction(L_, traceback);
        lua_getglobal(L_, "require");
        lua_pushstring(L_, s.get<std::string>().c_str());
        if (lua_pcall(L_, 1, 0, -3) != 0) {
            std::fprintf(stderr, "[lua] %s\n", lua_tostring(L_, -1));
            lua_pop(L_, 1);
            ++failed;
        }
        lua_pop(L_, 1);
    }
    std::printf("[clover] %zu scripts, %d failed\n", init["luaScripts"].size(), failed);

    // 2. Default scene becomes the live world.
    std::string sceneId = init.value("defaultScene", "");
    Node* world = instantiateScene(sceneId);
    if (!world) {
        std::fprintf(stderr, "[clover] default scene %s missing\n", sceneId.c_str());
        return false;
    }
    root_ = takeNode(world);
    makeLive(root_.get());
    std::printf("[clover] world '%s' is live\n", root_->name.c_str());
    return true;
}

bool Runtime::setLocale(const std::string& language, int region) {
    std::string reg = regionFolder(region);
    std::vector<std::string> folders;
    for (size_t i = 0; i < localeFormats_.size(); ++i) {
        std::string f = localeFormats_[i];
        auto rep = [&](const std::string& key, const std::string& v) {
            for (size_t p; (p = f.find(key)) != std::string::npos;) f.replace(p, key.size(), v);
        };
        rep("<REGION>", reg);
        rep("<LANGUAGE>", language);
        folders.push_back(f);
    }
    if (folders.empty()) folders.push_back(reg + "_" + language);
    for (auto& folder : folders) {
        std::string text;
        if (!res_.readFile("/" + localizationRoot_ + "/" + folder + "/" + localizationFile_, text)) continue;
        json j = json::parse(text, nullptr, false);
        if (!j.is_object()) continue;
        strings_ = j.value("strings", json::object());
        language_ = language;
        region_ = region;
        std::printf("[clover] locale %s (strings/%s)\n", language.c_str(), folder.c_str());
        return true;
    }
    std::fprintf(stderr, "[clover] no strings for %s_%s\n", reg.c_str(), language.c_str());
    return false;
}

// ---------------------------------------------------------------- objects

void Runtime::bindObject(Object* obj, int classIdx) {
    if (obj->luaRef != LUA_NOREF || !classIdx) {
        pushObject(L(), obj);
        return;
    }
    classIdx = classIdx < 0 ? lua_gettop(L()) + classIdx + 1 : classIdx;
    pushObject(L(), obj);
    lua_pushvalue(L(), classIdx);
    lua_setmetatable(L(), -2);
}

Node* Runtime::createNode(const std::string& name) {
    auto n = std::make_unique<Node>();
    n->scriptType = "WorldNode";
    n->name = name;
    registry_.add(n.get());
    floatingNodes_.push_back(std::move(n));
    return floatingNodes_.back().get();
}

Component* Runtime::createComponent(CompType t) {
    auto c = makeComponent(json{{"type", compTypeName(t)}});
    registry_.add(c.get());
    floatingComps_.push_back(std::move(c));
    return floatingComps_.back().get();
}

Node* Runtime::instantiateScene(const std::string& sceneId) {
    const json* sj = res_.scene(sceneId);
    if (!sj) return nullptr;
    Instance inst = instantiate(*sj, registry_);
    Node* root = inst.root.get();
    floatingNodes_.push_back(std::move(inst.root));
    injectProperties(inst);
    return root;
}

// NES scene properties: plain values, {linkType, linkId} references,
// {scriptTypeVariable} class references, arrays and nested tables.
void Runtime::pushProperty(Instance& inst, const json& v) {
    if (v.is_object() && v.contains("linkType")) {
        std::string type = v.value("linkType", "");
        std::string id = v.value("linkId", "");
        if (type == "Component" || type == "WorldNode") {
            auto it = inst.byId.find(id);
            if (it == inst.byId.end()) lua_pushnil(L());
            else pushObject(L(), it->second);
        } else if (type == "Resource" || type == "UnlinkedResource") {
            if (id.empty() || !res_.find(id)) lua_pushnil(L());
            else pushResource(id, type == "Resource");
        } else {
            lua_pushnil(L());
        }
    } else if (v.is_object() && v.contains("scriptTypeVariable")) {
        lua_getglobal(L(), v["scriptTypeVariable"].get<std::string>().c_str());
    } else if (v.is_array()) {
        lua_createtable(L(), (int)v.size(), 0);
        for (size_t i = 0; i < v.size(); ++i) {
            pushProperty(inst, v[i]);
            lua_rawseti(L(), -2, (int)i + 1);
        }
    } else if (v.is_object()) {
        lua_newtable(L());
        for (auto& [k, sub] : v.items()) {
            pushProperty(inst, sub);
            lua_setfield(L(), -2, k.c_str());
        }
    } else if (v.is_boolean()) {
        lua_pushboolean(L(), v.get<bool>());
    } else if (v.is_number()) {
        lua_pushnumber(L(), v.get<double>());
    } else if (v.is_string()) {
        lua_pushstring(L(), v.get<std::string>().c_str());
    } else {
        lua_pushnil(L());
    }
}

void Runtime::injectProperties(Instance& inst) {
    for (auto& [id, obj] : inst.byId) {
        pushObject(L(), obj);
        if (!obj->isNode()) {
            pushObject(L(), static_cast<Component*>(obj)->owner);
            lua_setfield(L(), -2, "worldNode");
        }
        if (obj->properties.is_object())
            for (auto& [name, prop] : obj->properties.items()) {
                pushProperty(inst, prop);
                lua_setfield(L(), -2, name.c_str());
            }
        lua_pop(L(), 1);
    }
}

// ---------------------------------------------------------------- tree ownership

std::unique_ptr<Node> Runtime::takeNode(Node* n) {
    auto& vec = n->parent ? n->parent->children : floatingNodes_;
    for (auto it = vec.begin(); it != vec.end(); ++it)
        if (it->get() == n) {
            auto up = std::move(*it);
            vec.erase(it);
            n->parent = nullptr;
            return up;
        }
    if (root_.get() == n) return std::move(root_);
    return nullptr;
}

std::unique_ptr<Component> Runtime::takeComponent(Component* c) {
    auto& vec = c->owner ? c->owner->components : floatingComps_;
    for (auto it = vec.begin(); it != vec.end(); ++it)
        if (it->get() == c) {
            auto up = std::move(*it);
            vec.erase(it);
            c->owner = nullptr;
            return up;
        }
    return nullptr;
}

void Runtime::addChild(Node* parent, Node* child) {
    for (Node* p = parent; p; p = p->parent)
        if (p == child) return;  // would create a cycle
    bool wasLive = child->live;
    auto up = takeNode(child);
    if (!up) return;
    child->parent = parent;
    parent->children.push_back(std::move(up));
    if (parent->live && !wasLive) makeLive(child);
}

void Runtime::removeChild(Node* child) {
    if (!child->parent) return;
    if (child->live) stopSubtree(child);
    auto up = takeNode(child);
    if (up) floatingNodes_.push_back(std::move(up));
}

void Runtime::releaseTree(Node* n) {
    for (auto& c : n->children) releaseTree(c.get());
    for (auto& c : n->components) {
        if (c->type == CompType::Sound)
            if (auto* s = static_cast<SoundComp*>(c.get()); s->voice) audio_.stop(s->voice);
        releaseObject(L(), c.get());
        registry_.remove(c.get());
    }
    releaseObject(L(), n);
    registry_.remove(n);
}

void Runtime::destroyNode(Node* n) {
    if (n->live) stopSubtree(n);
    auto up = takeNode(n);
    releaseTree(n);
}

void Runtime::attachComponent(Node* n, Component* c) {
    auto up = takeComponent(c);
    if (!up) return;
    c->owner = n;
    n->components.push_back(std::move(up));
    pushObject(L(), c);
    pushObject(L(), n);
    lua_setfield(L(), -2, "worldNode");
    lua_pop(L(), 1);
    if (n->live) {
        c->live = true;
        startObject(c);
    }
}

void Runtime::detachComponent(Component* c) {
    if (c->started && c->live) {
        callMethod(c, "stop", 0);
        c->started = false;
    }
    c->live = false;
    auto up = takeComponent(c);
    if (up) floatingComps_.push_back(std::move(up));
}

void Runtime::destroyComponent(Component* c) {
    if (c->live && c->started) callMethod(c, "stop", 0);
    if (c->type == CompType::Sound)
        if (auto* s = static_cast<SoundComp*>(c); s->voice) audio_.stop(s->voice);
    auto up = takeComponent(c);
    releaseObject(L(), c);
    registry_.remove(c);
}

// ---------------------------------------------------------------- lifecycle

void Runtime::startObject(Object* o) {
    if (o->started || o->dead) return;
    o->started = true;
    if (!o->isNode()) {
        auto* c = static_cast<Component*>(o);
        if (c->type == CompType::Sound) {
            auto* s = static_cast<SoundComp*>(c);
            if (s->autoPlay && c->enabled) {
                pushObject(L(), c);
                lua_getfield(L(), -1, "play");
                lua_pushvalue(L(), -2);
                if (lua_pcall(L(), 1, 0, 0) != 0) lua_pop(L(), 1);
                lua_pop(L(), 1);
            }
        }
    }
    callMethod(o, "start", 0);
}

// Post-order: children, then the node's components, then the node.
void Runtime::makeLive(Node* n) {
    uint32_t self = n->handle;
    n->live = true;
    for (auto& c : n->components) c->live = true;

    std::vector<uint32_t> kids, comps;
    for (auto& c : n->children) kids.push_back(c->handle);
    for (auto& c : n->components) comps.push_back(c->handle);
    for (uint32_t h : kids)
        if (auto* o = registry_.get(h); o && o->isNode()) makeLive(static_cast<Node*>(o));
    for (uint32_t h : comps)
        if (auto* o = registry_.get(h)) startObject(o);
    if (auto* o = registry_.get(self)) startObject(o);
}

void Runtime::stopSubtree(Node* n) {
    uint32_t self = n->handle;
    if (n->started) callMethod(n, "stop", 0);
    if (!registry_.get(self)) return;
    n->started = false;
    n->live = false;
    std::vector<uint32_t> comps, kids;
    for (auto& c : n->components) comps.push_back(c->handle);
    for (auto& c : n->children) kids.push_back(c->handle);
    for (uint32_t h : comps)
        if (auto* o = registry_.get(h)) {
            if (o->started) callMethod(o, "stop", 0);
            o->started = false;
            o->live = false;
        }
    for (uint32_t h : kids)
        if (auto* o = registry_.get(h); o && o->isNode()) stopSubtree(static_cast<Node*>(o));
}

bool Runtime::callMethod(Object* obj, const char* method, int nargs) {
    // Capture the calling thread: script code run below may resume coroutines,
    // whose bindings re-point active_; we must clean up on our own stack.
    lua_State* L = this->L();
    pushObject(L, obj);
    lua_getfield(L, -1, method);
    if (!lua_isfunction(L, -1)) {
        lua_pop(L, 2 + nargs);
        return false;
    }
    // stack: args..., self, fn  ->  traceback, fn, self, args...
    int base = lua_gettop(L) - nargs - 1;
    lua_insert(L, base);       // fn
    lua_insert(L, base + 1);   // self
    lua_pushcfunction(L, traceback);
    lua_insert(L, base);
    int rc = lua_pcall(L, nargs + 1, 0, base);
    active_ = L;
    if (rc != 0) {
        const char* where = obj->isNode() ? static_cast<Node*>(obj)->name.c_str() : obj->scriptType.c_str();
        std::fprintf(stderr, "[lua] %s:%s: %s\n", where, method, lua_tostring(L, -1));
        lua_pop(L, 2);
        return false;
    }
    lua_pop(L, 1);
    return true;
}

bool Runtime::runExitHandler() {
    if (exitHandlerRef == LUA_NOREF || !L_) return false;
    active_ = L_;
    lua_pushcfunction(L_, traceback);
    lua_rawgeti(L_, LUA_REGISTRYINDEX, exitHandlerRef);
    int n = 0;
    if (exitHandlerSelf != LUA_NOREF) {
        lua_rawgeti(L_, LUA_REGISTRYINDEX, exitHandlerSelf);
        n = 1;
    }
    if (lua_pcall(L_, n, 0, -2 - n) != 0) {
        std::fprintf(stderr, "[lua] exit handler: %s\n", lua_tostring(L_, -1));
        lua_pop(L_, 1);
    }
    lua_pop(L_, 1);
    return true;
}

void Runtime::collectUpdates(Node* n, double dt, std::vector<uint32_t>& out) {
    if (!n->enabled) return;  // disabled subtrees do not update
    for (auto& c : n->components) {
        if (!c->enabled) continue;
        if (c->type == CompType::AnimatedSprite) {
            auto* a = static_cast<AnimSpriteComp*>(c.get());
            if (a->playing && a->autoUpdate) {
                a->timeMs += dt * 1000.0 * a->speed;
                if (!a->looped)
                    if (const auto* anim = res_.animation(a->animationId);
                        anim && (a->timeMs >= anim->totalMs || a->timeMs < 0)) {
                        a->timeMs = std::clamp(a->timeMs, 0.0, (double)anim->totalMs);
                        a->playing = false;
                    }
            }
        }
        if (c->type == CompType::Animator) advanceAnimator(static_cast<AnimatorComp*>(c.get()), dt);
        if (c->luaRef != LUA_NOREF) out.push_back(c->handle);
    }
    if (n->luaRef != LUA_NOREF && n->scriptType != "WorldNode") out.push_back(n->handle);
    for (auto& ch : n->children) collectUpdates(ch.get(), dt, out);
}

void Runtime::advanceAnimator(AnimatorComp* a, double dt, bool force) {
    const SceneAnimation* sa = res_.sceneAnimation(a->animationId);
    if (!sa) return;
    if (a->playing || force) {
        a->time += dt * a->speed;
        double d = sa->duration;
        if (a->time >= d || a->time < 0) {
            if (a->looped && d > 0) {
                a->time = std::fmod(a->time, d);
                if (a->time < 0) a->time += d;
            } else {
                a->time = std::clamp(a->time, 0.0, d);
                a->playing = false;
            }
        }
        a->dirty = true;
    }
    if (a->dirty) applyAnimator(a);
}

void Runtime::applyAnimator(AnimatorComp* a) {
    a->dirty = false;
    const SceneAnimation* sa = res_.sceneAnimation(a->animationId);
    if (!sa || !a->owner) return;
    float t = (float)a->time;
    for (const auto& tr : sa->tracks) {
        Node* n = a->owner;
        for (const auto& name : tr.path)
            if (!(n = n->childByName(name))) break;
        if (!n) continue;
        const std::string& p = tr.prop;
        if (!tr.compType.empty()) {
            auto* tc = static_cast<TextureComp*>(n->component(CompType::Texture));
            if (!tc || tr.compType != "TextureComponent") continue;
            if (p == "Texture") tc->textureId = tr.at(t).res;
            else if (p == "Width") tc->w = tr.eval(t);
            else if (p == "Height") tc->h = tr.eval(t);
            else if (p == "TextureOffsetX") tc->uvOffX = tr.eval(t);
            else if (p == "TextureOffsetY") tc->uvOffY = tr.eval(t);
            continue;
        }
        if (p == "Visible") n->visible = tr.at(t).b;
        else if (p == "Alpha") n->color.a = tr.eval(t);
        else if (p == "LocalPositionX") n->local.tx = tr.eval(t);
        else if (p == "LocalPositionY") n->local.ty = tr.eval(t);
        else if (p == "LocalRotation" || p == "LocalScaleX" || p == "LocalScaleY") {
            float r, sx, sy;
            n->getTRS(r, sx, sy);
            float v = tr.eval(t);
            if (p == "LocalRotation") r = v;
            else if (p == "LocalScaleX") sx = v;
            else sy = v;
            n->setTRS(r, sx, sy);
        }
    }
}

void Runtime::update(double dt) {
    active_ = L_;
    if (!L() || !root_) return;
    time_ += dt;
    auto pending = std::move(deferred_);
    deferred_.clear();
    for (auto& fn : pending) {
        active_ = L_;
        fn();
    }

    std::vector<uint32_t> list;
    collectUpdates(root_.get(), dt, list);
    for (uint32_t h : list) {
        Object* o = registry_.get(h);
        if (!o || !o->started) continue;
        active_ = L_;
        lua_pushnumber(L(), dt);
        callMethod(o, "update", 1);
        if (exit_) break;
    }
    active_ = L_;
}

static void dumpTree(Runtime& rt, Node* n, int depth, const Affine& parent, FILE* f) {
    Affine w = parent * n->local;
    std::fprintf(f, "%*s%s%s [%s] z=%d cat=%d pos=(%.0f,%.0f) s=(%.2f,%.2f) a=%.2f\n", depth * 2, "",
                 n->name.c_str(), n->enabled ? "" : " [off]", n->scriptType.c_str(), n->zIndex, n->category,
                 w.tx, w.ty, w.scaleX(), w.scaleY(), n->color.a);
    for (auto& c : n->components) {
        std::string extra;
        if (c->type == CompType::Label) extra = " \"" + rt.labelText(*static_cast<LabelComp*>(c.get())) + "\"";
        if (c->type == CompType::Sprite) extra = " " + static_cast<SpriteComp*>(c.get())->spriteId;
        if (c->type == CompType::Texture) extra = " " + static_cast<TextureComp*>(c.get())->textureId;
        int z = 0;
        float a = 1;
        if (c->type == CompType::Sprite || c->type == CompType::Texture || c->type == CompType::AnimatedSprite ||
            c->type == CompType::Label) {
            z = static_cast<VisualComp*>(c.get())->zIndex;
            a = static_cast<VisualComp*>(c.get())->color.a;
        }
        std::fprintf(f, "%*s- %s%s%s z=%d a=%.2f%s\n", depth * 2 + 2, "", compTypeName(c->type),
                     c->scriptType.empty() ? "" : ("/" + c->scriptType).c_str(), c->enabled ? "" : " [off]", z, a,
                     extra.c_str());
    }
    for (auto& ch : n->children) dumpTree(rt, ch.get(), depth + 1, w, f);
}

void Runtime::render() {
    if (!root_) return;
    static int frame = 0;
    static const char* dumpAt = std::getenv("OC_DUMP");
    static const char* dumpPath = std::getenv("OC_DUMP_PATH");
    if (dumpAt && ++frame == std::atoi(dumpAt)) {
        if (FILE* f = std::fopen(dumpPath ? dumpPath : "oc-tree.txt", "w")) {
            dumpTree(*this, root_.get(), 0, Affine{}, f);
            std::fclose(f);
        }
    }
    // Every enabled camera draws: offscreen ones (render targets) first,
    // then the screen's, by order.
    std::vector<std::pair<Node*, CameraComp*>> cams;
    std::function<void(Node*)> find = [&](Node* n) {
        if (!n->enabled) return;
        for (auto& c : n->components)
            if (c->type == CompType::Camera && c->enabled) cams.push_back({n, static_cast<CameraComp*>(c.get())});
        for (auto& ch : n->children) find(ch.get());
    };
    find(root_.get());
    std::stable_sort(cams.begin(), cams.end(), [](auto& x, auto& y) {
        bool ox = !x.second->renderTarget.empty(), oy = !y.second->renderTarget.empty();
        return ox != oy ? ox : x.second->order < y.second->order;
    });
    for (auto& [node, cam] : cams) {
        uint32_t w = kCanvasW, h = kCanvasH;
        if (!cam->renderTarget.empty()) {
            TextureId t = res_.texture(cam->renderTarget, true);
            if (!t || !res_.renderTargetSize(cam->renderTarget, w, h)) continue;
            gfx_.setTarget(t);
        } else {
            gfx_.setTarget(0);
        }
        if (cam->clearScreen) gfx_.clear(cam->clearColor);
        sceneRenderer_.render(root_.get(), node, cam->categoryMask, w, h);
    }
    gfx_.setTarget(0);
}

// ---------------------------------------------------------------- resources

ResObj* Runtime::resource(const std::string& id, bool linked) {
    auto it = resObjs_.find(id);
    if (it == resObjs_.end()) {
        ResObj r;
        r.id = id;
        r.type = res_.type(id);
        it = resObjs_.emplace(id, std::move(r)).first;
    }
    if (linked && !it->second.linked) linkResource(it->second);
    return &it->second;
}

void Runtime::pushResource(const std::string& id, bool linked) {
    ResObj* r = resource(id, linked);
    if (r->luaRef != LUA_NOREF) {
        lua_rawgeti(L(), LUA_REGISTRYINDEX, r->luaRef);
        return;
    }
    lua_newtable(L());
    lua_pushstring(L(), id.c_str());
    lua_setfield(L(), -2, "_rid");
    lua_getglobal(L(), "Resource");
    lua_setmetatable(L(), -2);
    lua_pushvalue(L(), -1);
    r->luaRef = luaL_ref(L(), LUA_REGISTRYINDEX);
}

ResObj* Runtime::toResource(int idx) {
    if (!lua_istable(L(), idx)) return nullptr;
    lua_getfield(L(), idx, "_rid");
    const char* id = lua_tostring(L(), -1);
    lua_pop(L(), 1);
    if (!id) return nullptr;
    auto it = resObjs_.find(id);
    return it == resObjs_.end() ? nullptr : &it->second;
}

// Loading is synchronous: link() finishes before it returns.
bool Runtime::linkResource(ResObj& r) {
    r.linked = true;
    if (r.type == "TextureResource" || r.type == "ImageResource") {
        TextureId t = res_.texture(r.id);
        r.error = res_.textureFailed(r.id) || t == 0;
    } else if (r.type == "FontResource") {
        r.error = font(r.id) == nullptr;
    } else if (r.type == "Scene") {
        r.error = res_.scene(r.id) == nullptr;
    } else if (r.type == "SoundResource") {
        r.error = !audio_.load(res_.pathOf(r.id));
    } else if (r.type == "SpriteResource") {
        r.error = res_.sprite(r.id) == nullptr;
    } else if (r.type == "SpriteAnimationResource") {
        r.error = res_.animation(r.id) == nullptr;
    } else if (r.type.empty()) {
        r.error = true;
    }
    if (r.error) std::fprintf(stderr, "[res] failed to load %s (%s)\n", r.id.c_str(), r.type.c_str());
    return !r.error;
}

std::string Runtime::hostResource(const std::string& type, const std::string& hostPath) {
    std::string id = "host:" + type + ":" + hostPath;
    if (!res_.find(id)) res_.registerHost(id, type, hostPath);
    (void)runtimeResources_;
    return id;
}

// ---------------------------------------------------------------- text

const Font* Runtime::font(const std::string& id) {
    if (id.empty()) return nullptr;
    if (auto it = fonts_.find(id); it != fonts_.end()) return it->second.get();
    std::unique_ptr<Font> f;
    std::string path = res_.pathOf(id);
    std::string bytes, err;
    if (!path.empty() && slurp(path, bytes)) {
        f = std::make_unique<Font>();
        if (!loadStaticFont(gfx_, bytes, *f, err)) {
            std::fprintf(stderr, "[font] %s: %s\n", path.c_str(), err.c_str());
            f.reset();
        }
    }
    Font* p = f.get();
    fonts_[id] = std::move(f);
    return p;
}

std::string Runtime::text(const std::string& id) const {
    if (auto it = strings_.find(id); it != strings_.end() && it->is_string()) return it->get<std::string>();
    return id;
}

std::string Runtime::labelText(const LabelComp& l) const { return l.stringId.empty() ? l.text : text(l.stringId); }

std::vector<TextItem> Runtime::labelItems(const LabelComp& l) {
    std::vector<TextItem> items;
    for (uint32_t cp : utf8Decode(labelText(l))) items.push_back({cp, {}});
    return items;
}

// ---------------------------------------------------------------- saves

std::string Runtime::savePath(const std::string& virt) const {
    std::string v = virt;
    while (!v.empty() && v[0] == '/') v.erase(0, 1);
    return cfg_.saveDir + "/" + v;
}

// ---------------------------------------------------------------- api

void Runtime::registerApi() {
    registerWorldApi(L());
    registerResourceApi(L());
    registerSystemApi(L());
}

}  // namespace oc::clover
