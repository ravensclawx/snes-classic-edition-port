// Object, WorldNode and component classes.
#include "clover/bind.h"
#include "clover/runtime.h"

#include <cmath>

namespace oc::clover {

namespace {

Runtime& RT(lua_State* L) { return runtime(L); }
float num(lua_State* L, int i) { return (float)luaL_checknumber(L, i); }
float optnum(lua_State* L, int i, float d) { return (float)luaL_optnumber(L, i, d); }

int push2(lua_State* L, double a, double b) {
    lua_pushnumber(L, a);
    lua_pushnumber(L, b);
    return 2;
}

// --- generic: work on nodes and components --------------------------------

Color* colorOf(Object* o) {
    if (o->isNode()) return &static_cast<Node*>(o)->color;
    auto* c = static_cast<Component*>(o);
    switch (c->type) {
    case CompType::Sprite: case CompType::AnimatedSprite: case CompType::Texture:
    case CompType::Label:
        return &static_cast<VisualComp*>(c)->color;
    default:
        return nullptr;
    }
}

Object* checkObj(lua_State* L, int i) {
    Object* o = toObject(L, i);
    if (!o) luaL_error(L, "expected a live object at argument %d", i);
    return o;
}

bool effectiveEnabled(Object* o) {
    if (o->isNode()) return static_cast<Node*>(o)->activeInHierarchy();
    auto* c = static_cast<Component*>(o);
    return c->enabled && (!c->owner || c->owner->activeInHierarchy());
}

void setEnabled(lua_State* L, Object* o, bool on) {
    if (o->isNode()) {
        static_cast<Node*>(o)->enabled = on;
        return;
    }
    auto* c = static_cast<Component*>(o);
    c->enabled = on;
    if (!on && c->type == CompType::Sound) {
        auto* s = static_cast<SoundComp*>(c);
        if (s->stopWhenDisabled && s->voice) RT(L).audio().stop(s->voice);
    }
}

int o_enable(lua_State* L) { setEnabled(L, checkObj(L, 1), true); return 0; }
int o_disable(lua_State* L) { setEnabled(L, checkObj(L, 1), false); return 0; }
int o_setEnabled(lua_State* L) { setEnabled(L, checkObj(L, 1), lua_toboolean(L, 2)); return 0; }
int o_isEnabled(lua_State* L) {
    Object* o = toObject(L, 1);
    lua_pushboolean(L, o && effectiveEnabled(o));
    return 1;
}
int o_isSelfEnabled(lua_State* L) {
    Object* o = toObject(L, 1);
    bool on = o && (o->isNode() ? static_cast<Node*>(o)->enabled : static_cast<Component*>(o)->enabled);
    lua_pushboolean(L, on);
    return 1;
}
int o_isDead(lua_State* L) {
    lua_pushboolean(L, toObject(L, 1) == nullptr);
    return 1;
}

int o_isInstanceOf(lua_State* L) {
    if (!lua_istable(L, 2) || !lua_getmetatable(L, 1)) {
        lua_pushboolean(L, 0);
        return 1;
    }
    while (true) {
        if (lua_rawequal(L, -1, 2)) {
            lua_pushboolean(L, 1);
            return 1;
        }
        if (!lua_getmetatable(L, -1)) break;
        lua_remove(L, -2);
    }
    lua_pushboolean(L, 0);
    return 1;
}

int o_destroy(lua_State* L) {
    Object* o = toObject(L, 1);
    if (!o) return 0;
    if (o->isNode()) RT(L).destroyNode(static_cast<Node*>(o));
    else RT(L).destroyComponent(static_cast<Component*>(o));
    return 0;
}

int o_setColor(lua_State* L) {
    Color* c = colorOf(checkObj(L, 1));
    if (c) *c = {num(L, 2), num(L, 3), num(L, 4), optnum(L, 5, c->a)};
    return 0;
}
// getColor* / getAlpha are inherited (own colour times every ancestor's, as
// drawn); getSelfColor* / getSelfAlpha are the object's own value.
Color inheritedColor(Object* o) {
    Color* own = colorOf(o);
    Color v = own ? *own : Color{};
    Node* n = o->isNode() ? static_cast<Node*>(o)->parent : static_cast<Component*>(o)->owner;
    for (; n; n = n->parent) v.r *= n->color.r, v.g *= n->color.g, v.b *= n->color.b, v.a *= n->color.a;
    return v;
}
int o_getColor(lua_State* L) {
    Color* own = colorOf(checkObj(L, 1));
    Color v = own ? *own : Color{};
    lua_pushnumber(L, v.r);
    lua_pushnumber(L, v.g);
    lua_pushnumber(L, v.b);
    lua_pushnumber(L, v.a);
    return 4;
}
int o_getSelfColor(lua_State* L) {
    Color* c = colorOf(checkObj(L, 1));
    Color v = c ? *c : Color{};
    lua_pushnumber(L, v.r);
    lua_pushnumber(L, v.g);
    lua_pushnumber(L, v.b);
    lua_pushnumber(L, v.a);
    return 4;
}
#define COLOR_ACCESS(Ch, f)                                              \
    int o_setColor##Ch(lua_State* L) {                                   \
        if (Color* c = colorOf(checkObj(L, 1))) c->f = num(L, 2);        \
        return 0;                                                        \
    }                                                                    \
    int o_getSelfColor##Ch(lua_State* L) {                               \
        Color* c = colorOf(checkObj(L, 1));                              \
        lua_pushnumber(L, c ? c->f : 1.0);                               \
        return 1;                                                        \
    }                                                                    \
    int o_getColor##Ch(lua_State* L) {                                   \
        return o_getSelfColor##Ch(L);                                    \
    }
COLOR_ACCESS(R, r)
COLOR_ACCESS(G, g)
COLOR_ACCESS(B, b)
COLOR_ACCESS(A, a)
#undef COLOR_ACCESS

// node:setClipRect(left, top, right, bottom): what's under the node is cut to
// that rect of its own space (y-up); node:setClipRect() stops cutting.
int o_setClipRect(lua_State* L) {
    Object* o = checkObj(L, 1);
    if (!o->isNode()) return 0;
    Node* n = static_cast<Node*>(o);
    n->clips = lua_gettop(L) >= 5;
    for (int i = 0; n->clips && i < 4; ++i) n->clipRect[i] = (float)luaL_checknumber(L, i + 2);
    return 0;
}

int o_setZIndex(lua_State* L) {
    Object* o = checkObj(L, 1);
    int z = (int)luaL_checknumber(L, 2);
    if (o->isNode()) static_cast<Node*>(o)->zIndex = z;
    else if (auto* c = static_cast<Component*>(o); c->type == CompType::Clickable)
        static_cast<ClickableComp*>(c)->zIndex = z;
    else if (colorOf(c)) static_cast<VisualComp*>(c)->zIndex = z;
    return 0;
}
// z accumulates down the tree: set the node's own so its total is z.
int n_setWorldZIndex(lua_State* L) {
    Node* n = checkNode(L, 1);
    int z = (int)luaL_checknumber(L, 2);
    for (Node* p = n->parent; p; p = p->parent) z -= p->zIndex;
    n->zIndex = z;
    return 0;
}
int n_getWorldZIndex(lua_State* L) {
    int z = 0;
    for (Node* p = checkNode(L, 1); p; p = p->parent) z += p->zIndex;
    lua_pushinteger(L, z);
    return 1;
}
// A node is drawn by the cameras whose categoryMask has its category's bit.
int n_setCategory(lua_State* L) { checkNode(L, 1)->category = (uint32_t)luaL_checknumber(L, 2); return 0; }
int n_getCategory(lua_State* L) { lua_pushinteger(L, checkNode(L, 1)->category); return 1; }
int o_getZIndex(lua_State* L) {
    Object* o = checkObj(L, 1);
    int z = 0;
    if (o->isNode()) z = static_cast<Node*>(o)->zIndex;
    else if (auto* c = static_cast<Component*>(o); c->type == CompType::Clickable)
        z = static_cast<ClickableComp*>(c)->zIndex;
    else if (colorOf(c)) z = static_cast<VisualComp*>(c)->zIndex;
    lua_pushinteger(L, z);
    return 1;
}

int o_setVisible(lua_State* L) {
    Object* o = checkObj(L, 1);
    bool v = lua_toboolean(L, 2);
    if (o->isNode()) static_cast<Node*>(o)->visible = v;
    else if (colorOf(o)) static_cast<VisualComp*>(o)->visible = v;
    return 0;
}
int o_isVisible(lua_State* L) {
    Object* o = checkObj(L, 1);
    bool v = o->isNode() ? static_cast<Node*>(o)->visible
             : colorOf(o) ? static_cast<VisualComp*>(o)->visible : true;
    lua_pushboolean(L, v);
    return 1;
}

int o_setUpdateOrder(lua_State* L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    (void)luaL_checknumber(L, 2);
    return 0;
}

// --- WorldNode ---------------------------------------------------------------

int n_create(lua_State* L) {
    Node* n = RT(L).createNode();
    RT(L).bindObject(n, lua_istable(L, 1) ? 1 : 0);
    return 1;
}

// Frees a node and its subtree (our app rebuilds screens).
int n_destroy(lua_State* L) {
    if (Node* n = toNode(L, 1)) RT(L).destroyNode(n);
    return 0;
}

int n_addChildNode(lua_State* L) {
    RT(L).addChild(checkNode(L, 1), checkNode(L, 2));
    return 0;
}
int n_removeChildNode(lua_State* L) {
    Node* c = toNode(L, 2);
    if (c && c->parent == toNode(L, 1)) RT(L).removeChild(c);
    return 0;
}
int n_setNewParent(lua_State* L) {
    Node* n = checkNode(L, 1);
    Node* p = toNode(L, 2);
    if (p) {
        Affine w = n->world();
        RT(L).addChild(p, n);
        (void)w;
    } else {
        RT(L).removeChild(n);
    }
    return 0;
}
int n_getParentNode(lua_State* L) {
    pushObjectOrNil(L, checkNode(L, 1)->parent);
    return 1;
}
int n_getFirstChildNode(lua_State* L) {
    Node* n = checkNode(L, 1);
    pushObjectOrNil(L, n->children.empty() ? nullptr : n->children.front().get());
    return 1;
}
int n_getSiblingNode(lua_State* L) {
    Node* n = checkNode(L, 1);
    Node* next = nullptr;
    if (n->parent) {
        auto& v = n->parent->children;
        for (size_t i = 0; i + 1 < v.size(); ++i)
            if (v[i].get() == n) next = v[i + 1].get();
    }
    pushObjectOrNil(L, next);
    return 1;
}
int n_getChildCount(lua_State* L) {
    lua_pushinteger(L, (lua_Integer)checkNode(L, 1)->children.size());
    return 1;
}
int n_getChildByName(lua_State* L) {
    pushObjectOrNil(L, checkNode(L, 1)->childByName(luaL_checkstring(L, 2)));
    return 1;
}
int n_getName(lua_State* L) {
    lua_pushstring(L, checkNode(L, 1)->name.c_str());
    return 1;
}
int n_setName(lua_State* L) {
    checkNode(L, 1)->name = luaL_checkstring(L, 2);
    return 0;
}

// components on a node; class arg matched by isInstanceOf
bool instanceOf(lua_State* L, int objIdx, int clsIdx) {
    lua_pushcfunction(L, o_isInstanceOf);
    lua_pushvalue(L, objIdx);
    lua_pushvalue(L, clsIdx);
    lua_call(L, 2, 1);
    bool r = lua_toboolean(L, -1);
    lua_pop(L, 1);
    return r;
}
int n_getComponent(lua_State* L) {
    Node* n = checkNode(L, 1);
    if (!lua_istable(L, 2)) {
        lua_pushnil(L);
        return 1;
    }
    for (auto& c : n->components) {
        pushObject(L, c.get());
        if (instanceOf(L, lua_gettop(L), 2)) return 1;
        lua_pop(L, 1);
    }
    lua_pushnil(L);
    return 1;
}
int n_getComponents(lua_State* L) {
    Node* n = checkNode(L, 1);
    bool all = !lua_istable(L, 2);
    lua_newtable(L);
    int out = lua_gettop(L), i = 0;
    for (auto& c : n->components) {
        pushObject(L, c.get());
        if (all || instanceOf(L, lua_gettop(L), 2)) lua_rawseti(L, out, ++i);
        else lua_pop(L, 1);
    }
    return 1;
}
int n_attachComponent(lua_State* L) {
    RT(L).attachComponent(checkNode(L, 1), checkComponent(L, 2));
    return 0;
}
int n_detachComponent(lua_State* L) {
    if (Component* c = toComponent(L, 2)) RT(L).detachComponent(c);
    return 0;
}

// transform
Affine& loc(lua_State* L) { return checkNode(L, 1)->local; }
int n_getLocalPosition(lua_State* L) { auto& m = loc(L); return push2(L, m.tx, m.ty); }
int n_setLocalPosition(lua_State* L) { auto& m = loc(L); m.tx = num(L, 2); m.ty = num(L, 3); return 0; }
int n_getLocalPositionX(lua_State* L) { lua_pushnumber(L, loc(L).tx); return 1; }
int n_getLocalPositionY(lua_State* L) { lua_pushnumber(L, loc(L).ty); return 1; }
int n_setLocalPositionX(lua_State* L) { loc(L).tx = num(L, 2); return 0; }
int n_setLocalPositionY(lua_State* L) { loc(L).ty = num(L, 2); return 0; }
int n_translate(lua_State* L) { auto& m = loc(L); m.tx += num(L, 2); m.ty += optnum(L, 3, 0); return 0; }

int n_getLocalScale(lua_State* L) {
    float r, sx, sy;
    checkNode(L, 1)->getTRS(r, sx, sy);
    return push2(L, sx, sy);
}
int n_setLocalScale(lua_State* L) {
    Node* n = checkNode(L, 1);
    float r, sx, sy;
    n->getTRS(r, sx, sy);
    float x = num(L, 2);
    n->setTRS(r, x, optnum(L, 3, x));
    return 0;
}
int n_getLocalScaleX(lua_State* L) { return n_getLocalScale(L), lua_pop(L, 1), 1; }
int n_getLocalScaleY(lua_State* L) { return n_getLocalScale(L), lua_remove(L, -2), 1; }
int n_setLocalScaleX(lua_State* L) {
    Node* n = checkNode(L, 1);
    float r, sx, sy;
    n->getTRS(r, sx, sy);
    n->setTRS(r, num(L, 2), sy);
    return 0;
}
int n_setLocalScaleY(lua_State* L) {
    Node* n = checkNode(L, 1);
    float r, sx, sy;
    n->getTRS(r, sx, sy);
    n->setTRS(r, sx, num(L, 2));
    return 0;
}
int n_getLocalRotation(lua_State* L) {
    float r, sx, sy;
    checkNode(L, 1)->getTRS(r, sx, sy);
    lua_pushnumber(L, r);
    return 1;
}
int n_setLocalRotation(lua_State* L) {
    Node* n = checkNode(L, 1);
    float r, sx, sy;
    n->getTRS(r, sx, sy);
    n->setTRS(num(L, 2), sx, sy);
    return 0;
}

Affine parentWorld(Node* n) { return n->parent ? n->parent->world() : Affine{}; }
int n_getWorldPosition(lua_State* L) { Affine w = checkNode(L, 1)->world(); return push2(L, w.tx, w.ty); }
int n_setWorldPosition(lua_State* L) {
    Node* n = checkNode(L, 1);
    float x, y;
    parentWorld(n).inverse().apply(num(L, 2), num(L, 3), x, y);
    n->local.tx = x;
    n->local.ty = y;
    return 0;
}
int n_getWorldScale(lua_State* L) { Affine w = checkNode(L, 1)->world(); return push2(L, w.scaleX(), w.scaleY()); }
int n_getWorldTransform(lua_State* L) {
    Affine w = checkNode(L, 1)->world();
    for (float v : {w.a, w.b, w.tx, w.c, w.d, w.ty}) lua_pushnumber(L, v);
    return 6;
}
int n_setWorldTransform(lua_State* L) {
    Node* n = checkNode(L, 1);
    Affine m{num(L, 2), num(L, 3), num(L, 4), num(L, 5), num(L, 6), num(L, 7)};
    n->local = parentWorld(n).inverse() * m;
    return 0;
}
int n_localToWorldPosition(lua_State* L) {
    float x, y;
    checkNode(L, 1)->world().apply(num(L, 2), num(L, 3), x, y);
    return push2(L, x, y);
}
int n_worldToLocalPosition(lua_State* L) {
    float x, y;
    checkNode(L, 1)->world().inverse().apply(num(L, 2), num(L, 3), x, y);
    return push2(L, x, y);
}
int n_worldToLocalDirection(lua_State* L) {
    Affine inv = checkNode(L, 1)->world().inverse();
    inv.tx = inv.ty = 0;
    float x, y;
    inv.apply(num(L, 2), num(L, 3), x, y);
    return push2(L, x, y);
}

// --- Component ---------------------------------------------------------------

int c_getNode(lua_State* L) {
    pushObjectOrNil(L, checkComponent(L, 1)->owner);
    return 1;
}

template <CompType T>
int c_create(lua_State* L) {
    Component* c = RT(L).createComponent(T);
    RT(L).bindObject(c, lua_istable(L, 1) ? 1 : 0);
    return 1;
}

// visual sizes
int v_getSize(lua_State* L) {
    Component* c = checkComponent(L, 1);
    Runtime& rt = RT(L);
    switch (c->type) {
    case CompType::Sprite: {
        auto* s = static_cast<SpriteComp*>(c);
        if (s->hasSize) return push2(L, s->w, s->h);
        const SpriteFrame* f = s->spriteId.empty() ? nullptr : rt.resources().sprite(s->spriteId);
        return f ? push2(L, f->w, f->h) : push2(L, 0, 0);
    }
    case CompType::AnimatedSprite: {
        auto* s = static_cast<AnimSpriteComp*>(c);
        if (s->hasSize) return push2(L, s->w, s->h);
        const SpriteAnimation* a = rt.resources().animation(s->animationId);
        const SpriteFrame* f = a && !a->frames.empty() ? rt.resources().sprite(a->frames[0].spriteId) : nullptr;
        return f ? push2(L, f->w, f->h) : push2(L, 0, 0);
    }
    case CompType::Texture: {
        auto* s = static_cast<TextureComp*>(c);
        if (s->w > 0 && s->h > 0) return push2(L, s->w, s->h);
        if (s->textureId.empty()) return push2(L, 0, 0);
        TextureId t = rt.resources().texture(s->textureId);
        uint32_t w = 0, h = 0;
        if (t != kSkipTexture) rt.resources().textureSize(t, w, h);
        return push2(L, w, h);
    }
    case CompType::Label: {
        auto* l = static_cast<LabelComp*>(c);
        TextLayout lay;
        if (!layoutLabel(rt, rt.resources(), *l, lay)) return push2(L, 0, 0);
        return push2(L, lay.width * l->scaleX, lay.height * l->scaleY);
    }
    default:
        return push2(L, 0, 0);
    }
}
int v_setSize(lua_State* L) {
    Component* c = checkComponent(L, 1);
    float w = num(L, 2), h = num(L, 3);
    if (c->type == CompType::Sprite) {
        auto* s = static_cast<SpriteComp*>(c);
        s->hasSize = true, s->w = w, s->h = h;
    } else if (c->type == CompType::AnimatedSprite) {
        auto* s = static_cast<AnimSpriteComp*>(c);
        s->hasSize = true, s->w = w, s->h = h;
    } else if (c->type == CompType::Texture) {
        auto* s = static_cast<TextureComp*>(c);
        s->w = w, s->h = h;
    }
    return 0;
}
int v_setWidth(lua_State* L) {
    Component* c = checkComponent(L, 1);
    if (c->type == CompType::Texture) static_cast<TextureComp*>(c)->w = num(L, 2);
    else if (c->type == CompType::Sprite) {
        auto* s = static_cast<SpriteComp*>(c);
        if (!s->hasSize) {
            const SpriteFrame* f = RT(L).resources().sprite(s->spriteId);
            s->h = f ? f->h : 0;
        }
        s->hasSize = true;
        s->w = num(L, 2);
    }
    return 0;
}
// Pivot as a fraction of the size, from the left and from the top.
int v_getPivot(lua_State* L) {
    Component* c = checkComponent(L, 1);
    switch (c->type) {
    case CompType::Texture: {
        auto* t = static_cast<TextureComp*>(c);
        return push2(L, t->pivotX, t->pivotY);
    }
    case CompType::Label: {
        auto* l = static_cast<LabelComp*>(c);
        auto frac = [](const std::string& a, const char* lo, const char* hi) {
            return a == lo ? 0.0 : a == hi ? 1.0 : 0.5;
        };
        return push2(L, frac(l->hAnchor, "Left", "Right"), frac(l->vAnchor, "Top", "Bottom"));
    }
    case CompType::Sprite: {
        auto* s = static_cast<SpriteComp*>(c);
        const SpriteFrame* f = s->spriteId.empty() ? nullptr : RT(L).resources().sprite(s->spriteId);
        if (f && f->w > 0 && f->h > 0) return push2(L, f->pivotX / f->w, f->pivotY / f->h);
        return push2(L, 0.5, 0.5);
    }
    default:
        return push2(L, 0.5, 0.5);
    }
}
int v_setPivot(lua_State* L) {
    Component* c = checkComponent(L, 1);
    if (c->type == CompType::Texture) {
        auto* t = static_cast<TextureComp*>(c);
        t->pivotX = num(L, 2);
        t->pivotY = num(L, 3);
    }
    return 0;
}
int v_setFlipH(lua_State* L) {
    if (colorOf(checkObj(L, 1))) static_cast<VisualComp*>(checkComponent(L, 1))->hFlip = lua_toboolean(L, 2);
    return 0;
}
int v_setFlipV(lua_State* L) {
    if (colorOf(checkObj(L, 1))) static_cast<VisualComp*>(checkComponent(L, 1))->vFlip = lua_toboolean(L, 2);
    return 0;
}
// Shaders: the NVN binaries can't run here; the renderer has stand-ins for the
// ones that matter (blur, bicubic) driven by these uniforms.
VisualComp* visual(lua_State* L) {
    Object* o = checkObj(L, 1);
    return colorOf(o) ? static_cast<VisualComp*>(o) : nullptr;
}
int v_setShader(lua_State* L) {
    if (VisualComp* v = visual(L)) {
        ResObj* r = RT(L).toResource(2);
        v->material = r ? r->id : "";
    }
    return 0;
}
int v_getShader(lua_State* L) {
    VisualComp* v = visual(L);
    if (!v || v->material.empty()) lua_pushnil(L);
    else RT(L).pushResource(v->material, true);
    return 1;
}
int v_setUniform(lua_State* L) {
    if (VisualComp* v = visual(L)) {
        std::array<float, 4> u{};
        for (int i = 0; i < 4; ++i) u[i] = (float)luaL_optnumber(L, 3 + i, 0);
        v->uniforms[luaL_checkstring(L, 2)] = u;
    }
    return 0;
}
int v_unsetUniforms(lua_State* L) {
    if (VisualComp* v = visual(L)) v->uniforms.clear();
    return 0;
}

// sprite
int s_setSprite(lua_State* L) {
    Component* c = checkComponent(L, 1);
    ResObj* r = RT(L).toResource(2);
    std::string id = r ? r->id : "";
    if (r && r->type != "SpriteResource") id = RT(L).resources().spriteForImage(r->id);
    if (c->type == CompType::Sprite) static_cast<SpriteComp*>(c)->spriteId = id;
    return 0;
}
int s_getSprite(lua_State* L) {
    Component* c = checkComponent(L, 1);
    if (c->type != CompType::Sprite || static_cast<SpriteComp*>(c)->spriteId.empty()) lua_pushnil(L);
    else RT(L).pushResource(static_cast<SpriteComp*>(c)->spriteId, true);
    return 1;
}

// texture
int t_setTexture(lua_State* L) {
    auto* t = checkComp<TextureComp>(L, 1);
    ResObj* r = RT(L).toResource(2);
    t->textureId = r ? r->id : "";
    return 0;
}
int t_getTexture(lua_State* L) {
    auto* t = checkComp<TextureComp>(L, 1);
    if (t->textureId.empty()) lua_pushnil(L);
    else RT(L).pushResource(t->textureId, true);
    return 1;
}

int t_setTextureRepeat(lua_State* L) {
    auto* t = checkComp<TextureComp>(L, 1);
    t->uvRepX = num(L, 2);
    t->uvRepY = optnum(L, 3, t->uvRepX);
    return 0;
}
int t_getTextureRepeat(lua_State* L) { auto* t = checkComp<TextureComp>(L, 1); return push2(L, t->uvRepX, t->uvRepY); }
int t_setTextureOffset(lua_State* L) {
    auto* t = checkComp<TextureComp>(L, 1);
    t->uvOffX = num(L, 2);
    t->uvOffY = optnum(L, 3, 0);
    return 0;
}
int t_getTextureOffset(lua_State* L) { auto* t = checkComp<TextureComp>(L, 1); return push2(L, t->uvOffX, t->uvOffY); }
int t_setWrapModes(lua_State* L) {
    auto* t = checkComp<TextureComp>(L, 1);
    t->wrapU = (int)luaL_optnumber(L, 2, 0);
    t->wrapV = (int)luaL_optnumber(L, 3, t->wrapU);
    return 0;
}

// animated sprite
AnimSpriteComp* anim(lua_State* L) {
    Component* c = checkComponent(L, 1);
    if (c->type != CompType::AnimatedSprite) luaL_error(L, "not an AnimatedSpriteComponent");
    return static_cast<AnimSpriteComp*>(c);
}
int a_play(lua_State* L) { anim(L)->playing = true; return 0; }
int a_stop(lua_State* L) { anim(L)->playing = false; return 0; }
int a_reset(lua_State* L) {
    auto* a = anim(L);
    const SpriteAnimation* sa = RT(L).resources().animation(a->animationId);
    a->timeMs = (a->speed < 0 && sa) ? sa->totalMs : 0;
    return 0;
}
int a_restart(lua_State* L) { a_reset(L); anim(L)->playing = true; return 0; }
int a_isPlaying(lua_State* L) { lua_pushboolean(L, anim(L)->playing); return 1; }
int a_setSpeed(lua_State* L) { anim(L)->speed = num(L, 2); return 0; }
int a_setAutoPlay(lua_State* L) {
    Component* c = checkComponent(L, 1);
    if (c->type == CompType::AnimatedSprite) static_cast<AnimSpriteComp*>(c)->playing = lua_toboolean(L, 2);
    if (c->type == CompType::Sound) static_cast<SoundComp*>(c)->autoPlay = lua_toboolean(L, 2);
    return 0;
}
int a_setAutoUpdate(lua_State* L) { anim(L)->autoUpdate = lua_toboolean(L, 2); return 0; }
int a_setEventListener(lua_State* L) {
    lua_settop(L, 2);
    lua_setfield(L, 1, "__eventListener");
    return 0;
}
int a_getEventListener(lua_State* L) {
    lua_getfield(L, 1, "__eventListener");
    return 1;
}

// label
LabelComp* label(lua_State* L) {
    Component* c = checkComponent(L, 1);
    if (c->type != CompType::Label) luaL_error(L, "not a LabelComponent");
    return static_cast<LabelComp*>(c);
}
int l_setText(lua_State* L) {
    auto* l = label(L);
    l->text = luaL_optstring(L, 2, "");
    l->stringId.clear();
    return 0;
}
int l_setTextFromStringId(lua_State* L) {
    label(L)->stringId = luaL_checkstring(L, 2);
    return 0;
}
int l_getText(lua_State* L) {
    lua_pushstring(L, RT(L).labelText(*label(L)).c_str());
    return 1;
}
int l_getFontResource(lua_State* L) {
    auto* l = label(L);
    if (l->fontResource.empty()) lua_pushnil(L);
    else RT(L).pushResource(l->fontResource, false);
    return 1;
}
int l_setFontResource(lua_State* L) {
    ResObj* r = RT(L).toResource(2);
    if (r) label(L)->fontResource = r->id;
    return 0;
}
int l_setLineHeightOffset(lua_State* L) { label(L)->lineHeightOffset = num(L, 2); return 0; }
int l_setCharacterSpacingOffset(lua_State* L) { label(L)->charSpacing = num(L, 2); return 0; }
int l_setTextScale(lua_State* L) {
    auto* l = label(L);
    l->scaleX = num(L, 2);
    l->scaleY = optnum(L, 3, l->scaleX);
    return 0;
}
int l_setLocalVariable(lua_State* L) {
    auto* l = label(L);
    const char* v = lua_tostring(L, 3);
    l->localVars[luaL_checkstring(L, 2)] = v ? v : "";
    return 0;
}
int l_setLocalIntVariable(lua_State* L) {
    label(L)->localVars[luaL_checkstring(L, 2)] = std::to_string((long long)luaL_checknumber(L, 3));
    return 0;
}
int l_setFlags(lua_State* L) {
    auto* l = label(L);
    int f = (int)luaL_checknumber(L, 2);
    // TEXTLAYOUT_HLEFT=1 HCENTER=2 HRIGHT=4 VCENTER=8
    if (f & 1) l->alignment = l->hAnchor = "Left";
    if (f & 2) l->alignment = l->hAnchor = "Center";
    if (f & 4) l->alignment = l->hAnchor = "Right";
    if (f & 8) l->vAnchor = "Center";
    return 0;
}

int l_getLineHeightOffset(lua_State* L) { lua_pushnumber(L, label(L)->lineHeightOffset); return 1; }
int l_getCharacterSpacingOffset(lua_State* L) { lua_pushnumber(L, label(L)->charSpacing); return 1; }
int l_getTextScale(lua_State* L) { auto* l = label(L); return push2(L, l->scaleX, l->scaleY); }
int l_setTextOffset(lua_State* L) { auto* l = label(L); l->textOffX = num(L, 2); l->textOffY = optnum(L, 3, 0); return 0; }
int l_getTextOffset(lua_State* L) { auto* l = label(L); return push2(L, l->textOffX, l->textOffY); }
int l_hasWordWrap(lua_State* L) { lua_pushboolean(L, label(L)->wordWrap); return 1; }
int l_getWrapWidth(lua_State* L) { lua_pushnumber(L, label(L)->wrapWidth); return 1; }
int l_setWordWrap(lua_State* L) { label(L)->wordWrap = lua_toboolean(L, 2); return 0; }
int l_setHasShadow(lua_State* L) { label(L)->hasShadow = lua_toboolean(L, 2); return 0; }
int l_hasShadow(lua_State* L) { lua_pushboolean(L, label(L)->hasShadow); return 1; }
int l_setShadowColor(lua_State* L) {
    auto* l = label(L);
    l->shadowColor = {num(L, 2), num(L, 3), num(L, 4), optnum(L, 5, 1)};
    return 0;
}
int l_setShadowOffset(lua_State* L) { auto* l = label(L); l->shadowX = num(L, 2); l->shadowY = num(L, 3); return 0; }
int l_setMonospaced(lua_State* L) { label(L)->monospaced = lua_toboolean(L, 2); return 0; }
int l_isMonospaced(lua_State* L) { lua_pushboolean(L, label(L)->monospaced); return 1; }
int l_noop(lua_State*) { return 0; }
// TEXTLAYOUT_* flags (values from bind_sys.cpp).
int l_getFlags(lua_State* L) {
    auto* l = label(L);
    int f = 0;
    f |= l->hAnchor == "Left" ? 1 : l->hAnchor == "Right" ? 4 : 2;
    f |= l->vAnchor == "Top" ? 8 : l->vAnchor == "Bottom" ? 32 : 16;
    f |= l->alignment == "Left" ? 128 : l->alignment == "Right" ? 512 : 256;
    if (l->monospaced) f |= 2048;
    lua_pushinteger(L, f);
    return 1;
}
int l_setFlagsNes(lua_State* L) {
    auto* l = label(L);
    int f = (int)luaL_checknumber(L, 2);
    if (f & 1) l->hAnchor = "Left";
    if (f & 2) l->hAnchor = "Center";
    if (f & 4) l->hAnchor = "Right";
    if (f & 8) l->vAnchor = "Top";
    if (f & 16) l->vAnchor = "Center";
    if (f & 32) l->vAnchor = "Bottom";
    if (f & 128) l->alignment = "Left";
    if (f & 256) l->alignment = "Center";
    if (f & 512) l->alignment = "Right";
    l->monospaced = (f & 2048) != 0;
    return 0;
}

// Our app's layout helpers.
int l_setWrapWidth(lua_State* L) {
    auto* l = label(L);
    l->wrapWidth = (float)luaL_optnumber(L, 2, 0);
    l->wordWrap = l->wrapWidth > 0;
    return 0;
}
// (h "Left"|"Center"|"Right", v "Top"|"Center"|"Bottom"); alignment follows h.
int l_setAnchor(lua_State* L) {
    auto* l = label(L);
    l->alignment = l->hAnchor = luaL_checkstring(L, 2);
    l->vAnchor = luaL_optstring(L, 3, "Center");
    return 0;
}
int t_setUVRect(lua_State* L) {
    Component* c = checkComponent(L, 1);
    if (c->type != CompType::Texture) return 0;
    auto* t = static_cast<TextureComp*>(c);
    t->uvOffX = (float)luaL_checknumber(L, 2), t->uvOffY = (float)luaL_checknumber(L, 3);
    t->uvRepX = (float)luaL_checknumber(L, 4), t->uvRepY = (float)luaL_checknumber(L, 5);
    t->wrapU = t->wrapV = (int)luaL_optnumber(L, 6, 2);
    return 0;
}
int v_setNearest(lua_State* L) {
    Component* c = checkComponent(L, 1);
    if (c->type == CompType::Texture || c->type == CompType::Sprite || c->type == CompType::Label)
        static_cast<VisualComp*>(c)->nearest = lua_toboolean(L, 2);
    return 0;
}
int v_setBlendPreset(lua_State* L) {
    if (VisualComp* v = visual(L)) v->blendMode = (int)luaL_checknumber(L, 2);
    return 0;
}
int v_getBlendPreset(lua_State* L) {
    VisualComp* v = visual(L);
    lua_pushinteger(L, v ? v->blendMode : 0);
    return 1;
}
int v_getLayer(lua_State* L) {
    VisualComp* v = visual(L);
    lua_pushinteger(L, v ? v->layer : 0);
    return 1;
}
int v_setLayer(lua_State* L) {
    Component* c = checkComponent(L, 1);
    if (c->type != CompType::Sound && c->type != CompType::Clickable && c->type != CompType::Camera &&
        c->type != CompType::Script)
        static_cast<VisualComp*>(c)->layer = (int)luaL_checknumber(L, 2);
    return 0;
}

// sound
SoundComp* sound(lua_State* L) {
    Component* c = checkComponent(L, 1);
    if (c->type != CompType::Sound) luaL_error(L, "not a SoundComponent");
    return static_cast<SoundComp*>(c);
}
int snd_play(lua_State* L) {
    auto* s = sound(L);
    Runtime& rt = RT(L);
    std::string path = rt.resources().pathOf(s->soundId);
    if (path.empty()) return 0;
    if (s->voice) rt.audio().stop(s->voice);
    s->voice = rt.audio().play(path, s->volume, s->pan, s->pitch, s->loop);
    return 0;
}
int snd_stop(lua_State* L) {
    auto* s = sound(L);
    if (s->voice) RT(L).audio().stop(s->voice);
    s->voice = 0;
    return 0;
}
int snd_isPlaying(lua_State* L) {
    auto* s = sound(L);
    lua_pushboolean(L, s->voice && RT(L).audio().playing(s->voice));
    return 1;
}
int snd_setVolume(lua_State* L) {
    auto* s = sound(L);
    s->volume = num(L, 2);
    if (s->voice) RT(L).audio().setVolume(s->voice, s->volume);
    return 0;
}
int snd_getVolume(lua_State* L) { lua_pushnumber(L, sound(L)->volume); return 1; }
int snd_getSamplePosition(lua_State* L) {
    auto* s = sound(L);
    lua_pushnumber(L, s->voice ? RT(L).audio().position(s->voice) : 0);
    return 1;
}
int snd_setLoop(lua_State* L) { sound(L)->loop = lua_toboolean(L, 2); return 0; }
int snd_isLooped(lua_State* L) { lua_pushboolean(L, sound(L)->loop); return 1; }
int snd_getPitch(lua_State* L) { lua_pushnumber(L, sound(L)->pitch); return 1; }
int snd_getPan(lua_State* L) { lua_pushnumber(L, sound(L)->pan); return 1; }
int snd_setPan(lua_State* L) { sound(L)->pan = num(L, 2); return 0; }
int snd_setPitch(lua_State* L) { sound(L)->pitch = num(L, 2); return 0; }
int snd_setSoundResource(lua_State* L) {
    ResObj* r = RT(L).toResource(2);
    sound(L)->soundId = r ? r->id : "";
    return 0;
}
int snd_getSoundResource(lua_State* L) {
    auto* s = sound(L);
    if (s->soundId.empty()) lua_pushnil(L);
    else RT(L).pushResource(s->soundId, true);
    return 1;
}

// clickable
ClickableComp* click(lua_State* L) {
    Component* c = checkComponent(L, 1);
    if (c->type != CompType::Clickable) luaL_error(L, "not a ClickableComponent");
    return static_cast<ClickableComp*>(c);
}
int k_setClickListener(lua_State* L) {
    lua_settop(L, 2);
    lua_setfield(L, 1, "__clickListener");
    return 0;
}
int k_getClickListener(lua_State* L) {
    lua_getfield(L, 1, "__clickListener");
    return 1;
}
int k_setBoxShape(lua_State* L) { auto* k = click(L); k->boxW = num(L, 2); k->boxH = num(L, 3); return 0; }
int k_getBoxShapeSize(lua_State* L) { auto* k = click(L); return push2(L, k->boxW, k->boxH); }
int k_getCenter(lua_State* L) { auto* k = click(L); return push2(L, k->cx, k->cy); }
int k_raycastNearest(lua_State* L) { lua_pushnil(L); return 1; }  // no touch input on PC
int k_setAutoRaycastMask(lua_State*) { return 0; }

// camera
int cam_getTargetSize(lua_State* L) { return push2(L, kCanvasW, kCanvasH); }
// Screen coordinates are y-up from the bottom-left (GUI flips touch y).
int cam_worldToScreen(lua_State* L) { return push2(L, kCanvasW / 2.0 + num(L, 2), kCanvasH / 2.0 + num(L, 3)); }
int cam_screenToWorld(lua_State* L) { return push2(L, num(L, 2) - kCanvasW / 2.0, num(L, 3) - kCanvasH / 2.0); }
int cam_getTargetScreen(lua_State* L) { lua_pushinteger(L, 0); return 1; }
int cam_getTargetView(lua_State* L) {
    Component* c = checkComponent(L, 1);
    if (c->type != CompType::Camera) return 0;
    RT(L).pushResource(static_cast<CameraComp*>(c)->targetView, true);
    return 1;
}
int cam_front(lua_State* L) { lua_pushnil(L); return 1; }

const luaL_Reg kObject[] = {
    {"enable", o_enable}, {"disable", o_disable}, {"setEnabled", o_setEnabled},
    {"isEnabled", o_isEnabled}, {"isSelfEnabled", o_isSelfEnabled}, {"isDead", o_isDead},
    {"isInstanceOf", o_isInstanceOf}, {"destroy", o_destroy},
    {"setColor", o_setColor}, {"getColor", o_getColor}, {"getSelfColor", o_getSelfColor},
    {"setAlpha", o_setColorA}, {"getAlpha", o_getColorA}, {"getSelfAlpha", o_getSelfColorA},
    {"getSelfColorR", o_getSelfColorR}, {"getSelfColorG", o_getSelfColorG},
    {"getSelfColorB", o_getSelfColorB},
    {"setColorR", o_setColorR}, {"setColorG", o_setColorG}, {"setColorB", o_setColorB},
    {"getColorR", o_getColorR}, {"getColorG", o_getColorG}, {"getColorB", o_getColorB},
    {"setClipRect", o_setClipRect}, {"setZIndex", o_setZIndex}, {"getZIndex", o_getZIndex},
    {"setVisible", o_setVisible}, {"isVisible", o_isVisible},
    {"setUpdateOrder", o_setUpdateOrder}, {nullptr, nullptr}};

const luaL_Reg kWorldNode[] = {
    {"create", n_create}, {"destroy", n_destroy}, {"addChildNode", n_addChildNode}, {"removeChildNode", n_removeChildNode},
    {"setNewParent", n_setNewParent}, {"getParentNode", n_getParentNode},
    {"getFirstChildNode", n_getFirstChildNode}, {"getSiblingNode", n_getSiblingNode},
    {"getChildCount", n_getChildCount}, {"getChildByName", n_getChildByName},
    {"getName", n_getName}, {"setName", n_setName},
    {"getComponent", n_getComponent}, {"getComponents", n_getComponents},
    {"getAllComponents", n_getComponents}, {"attachComponent", n_attachComponent},
    {"detachComponent", n_detachComponent},
    {"getLocalPosition", n_getLocalPosition}, {"setLocalPosition", n_setLocalPosition},
    {"setWorldZIndex", n_setWorldZIndex}, {"getWorldZIndex", n_getWorldZIndex},
    {"setCategory", n_setCategory}, {"getCategory", n_getCategory},
    {"getLocalPositionX", n_getLocalPositionX}, {"getLocalPositionY", n_getLocalPositionY},
    {"setLocalPositionX", n_setLocalPositionX}, {"setLocalPositionY", n_setLocalPositionY},
    {"translate", n_translate},
    {"getLocalScale", n_getLocalScale}, {"setLocalScale", n_setLocalScale},
    {"getLocalScaleX", n_getLocalScaleX}, {"getLocalScaleY", n_getLocalScaleY},
    {"setLocalScaleX", n_setLocalScaleX}, {"setLocalScaleY", n_setLocalScaleY},
    {"getLocalRotation", n_getLocalRotation}, {"setLocalRotation", n_setLocalRotation},
    {"getWorldPosition", n_getWorldPosition}, {"setWorldPosition", n_setWorldPosition},
    {"getWorldScale", n_getWorldScale}, {"getWorldTransform", n_getWorldTransform},
    {"setWorldTransform", n_setWorldTransform}, {"localToWorldPosition", n_localToWorldPosition},
    {"worldToLocalPosition", n_worldToLocalPosition},
    {"worldToLocalDirection", n_worldToLocalDirection}, {nullptr, nullptr}};

const luaL_Reg kComponent[] = {{"getNode", c_getNode}, {nullptr, nullptr}};

const luaL_Reg kVisual[] = {
    {"getSize", v_getSize}, {"setSize", v_setSize}, {"setWidth", v_setWidth},
    {"getPivot", v_getPivot}, {"setPivot", v_setPivot},
    {"setFlipHorizontal", v_setFlipH}, {"setFlipVertical", v_setFlipV},
    {"setShader", v_setShader}, {"getShader", v_getShader},
    {"setShaderUniformFloat", v_setUniform}, {"setShaderUniformFloat2", v_setUniform},
    {"setShaderUniformFloat3", v_setUniform}, {"setShaderUniformFloat4", v_setUniform},
    {"unsetShaderUniforms", v_unsetUniforms}, {"setNearest", v_setNearest}, {"setLayer", v_setLayer},
    {"getLayer", v_getLayer}, {"setBlendPreset", v_setBlendPreset}, {"getBlendPreset", v_getBlendPreset},
    {nullptr, nullptr}};

const luaL_Reg kSprite[] = {{"create", c_create<CompType::Sprite>}, {"setSprite", s_setSprite},
                            {"getSprite", s_getSprite}, {nullptr, nullptr}};
const luaL_Reg kTexture[] = {{"create", c_create<CompType::Texture>}, {"setTexture", t_setTexture},
                             {"getTexture", t_getTexture}, {"setUVRect", t_setUVRect},
                             {"setTextureRepeat", t_setTextureRepeat}, {"getTextureRepeat", t_getTextureRepeat},
                             {"setTextureOffset", t_setTextureOffset}, {"getTextureOffset", t_getTextureOffset},
                             {"setWrapModes", t_setWrapModes}, {nullptr, nullptr}};
const luaL_Reg kAnim[] = {
    {"create", c_create<CompType::AnimatedSprite>}, {"play", a_play}, {"stop", a_stop},
    {"reset", a_reset}, {"restart", a_restart}, {"isPlaying", a_isPlaying},
    {"setSpeed", a_setSpeed}, {"setAutoPlay", a_setAutoPlay}, {"setAutoUpdate", a_setAutoUpdate},
    {"setEventListener", a_setEventListener}, {"getEventListener", a_getEventListener},
    {nullptr, nullptr}};
const luaL_Reg kLabel[] = {
    {"create", c_create<CompType::Label>}, {"setText", l_setText},
    {"setTextFromStringId", l_setTextFromStringId}, {"getText", l_getText},
    {"getFontResource", l_getFontResource}, {"setFontResource", l_setFontResource},
    {"setLineHeightOffset", l_setLineHeightOffset},
    {"setCharacterSpacingOffset", l_setCharacterSpacingOffset}, {"setTextScale", l_setTextScale},
    {"setLocalVariable", l_setLocalVariable}, {"setLocalIntVariable", l_setLocalIntVariable},
    {"setFlags", l_setFlagsNes}, {"getFlags", l_getFlags}, {"setWrapWidth", l_setWrapWidth},
    {"setAnchor", l_setAnchor}, {"getLineHeightOffset", l_getLineHeightOffset},
    {"getCharacterSpacingOffset", l_getCharacterSpacingOffset}, {"getTextScale", l_getTextScale},
    {"setTextOffset", l_setTextOffset}, {"getTextOffset", l_getTextOffset}, {"hasWordWrap", l_hasWordWrap},
    {"getWrapWidth", l_getWrapWidth}, {"setWordWrap", l_setWordWrap}, {"setHasShadow", l_setHasShadow},
    {"hasShadow", l_hasShadow}, {"setShadowColor", l_setShadowColor}, {"setShadowOffset", l_setShadowOffset},
    {"setMonospaced", l_setMonospaced}, {"isMonospaced", l_isMonospaced}, {"refreshText", l_noop},
    {"refreshTextAll", l_noop},
    {nullptr, nullptr}};
// The console closes ALSA before a game starts; our audio device stays open.
int snd_closeNativeDevice(lua_State*) { return 0; }
const luaL_Reg kSound[] = {
    {"create", c_create<CompType::Sound>}, {"play", snd_play}, {"stop", snd_stop},
    {"isPlaying", snd_isPlaying}, {"setVolume", snd_setVolume}, {"getVolume", snd_getVolume},
    {"setPan", snd_setPan}, {"setPitch", snd_setPitch}, {"setAutoPlay", a_setAutoPlay},
    {"setSoundResource", snd_setSoundResource}, {"getSoundResource", snd_getSoundResource},
    {"getSamplePosition", snd_getSamplePosition}, {"setLoop", snd_setLoop}, {"isLooped", snd_isLooped},
    {"getPitch", snd_getPitch}, {"getPan", snd_getPan}, {"closeNativeDevice", snd_closeNativeDevice},
    {nullptr, nullptr}};
int k_setLayer(lua_State* L) { checkComp<ClickableComp>(L, 1)->layer = (int)luaL_checknumber(L, 2); return 0; }
int k_getLayer(lua_State* L) { lua_pushinteger(L, checkComp<ClickableComp>(L, 1)->layer); return 1; }
const luaL_Reg kClickable[] = {
    {"setLayer", k_setLayer}, {"getLayer", k_getLayer},
    {"create", c_create<CompType::Clickable>}, {"setClickListener", k_setClickListener},
    {"getClickListener", k_getClickListener}, {"setBoxShape", k_setBoxShape},
    {"getBoxShapeSize", k_getBoxShapeSize}, {"getCenter", k_getCenter},
    {"raycastNearest", k_raycastNearest}, {"setAutoRaycastMask", k_setAutoRaycastMask},
    {nullptr, nullptr}};
int cam_setClearColor(lua_State* L) {
    auto* c = checkComp<CameraComp>(L, 1);
    c->clearColor = {(float)num(L, 2), (float)num(L, 3), (float)num(L, 4), (float)optnum(L, 5, 1)};
    return 0;
}
int cam_getClearColor(lua_State* L) {
    auto* c = checkComp<CameraComp>(L, 1);
    for (float v : {c->clearColor.r, c->clearColor.g, c->clearColor.b, c->clearColor.a}) lua_pushnumber(L, v);
    return 4;
}
int cam_setClearScreen(lua_State* L) { checkComp<CameraComp>(L, 1)->clearScreen = lua_toboolean(L, 2); return 0; }
int cam_setCategoryMask(lua_State* L) { checkComp<CameraComp>(L, 1)->categoryMask = (uint32_t)num(L, 2); return 0; }
int cam_getCategoryMask(lua_State* L) { lua_pushnumber(L, checkComp<CameraComp>(L, 1)->categoryMask); return 1; }

// animator (AnimatorComponent: plays a SceneAnimation)
AnimatorComp* animator(lua_State* L) {
    Component* c = checkComponent(L, 1);
    if (c->type != CompType::Animator) luaL_error(L, "not an AnimatorComponent");
    return static_cast<AnimatorComp*>(c);
}
int an_setSceneAnimation(lua_State* L) {
    auto* a = animator(L);
    ResObj* r = RT(L).toResource(2);
    a->animationId = r ? r->id : "";
    a->time = 0;
    a->dirty = true;
    return 0;
}
int an_getSceneAnimation(lua_State* L) {
    auto* a = animator(L);
    if (a->animationId.empty()) lua_pushnil(L);
    else RT(L).pushResource(a->animationId, true);
    return 1;
}
int an_play(lua_State* L) { animator(L)->playing = true; return 0; }
int an_stop(lua_State* L) { animator(L)->playing = false; return 0; }
int an_isStopped(lua_State* L) { lua_pushboolean(L, !animator(L)->playing); return 1; }
int an_isRunning(lua_State* L) { lua_pushboolean(L, animator(L)->playing); return 1; }
int an_setLoop(lua_State* L) { animator(L)->looped = lua_toboolean(L, 2); return 0; }
int an_isLooped(lua_State* L) { lua_pushboolean(L, animator(L)->looped); return 1; }
int an_setSpeed(lua_State* L) { animator(L)->speed = (float)num(L, 2); return 0; }
int an_getSpeed(lua_State* L) { lua_pushnumber(L, animator(L)->speed); return 1; }
int an_getCurrentTime(lua_State* L) { lua_pushnumber(L, animator(L)->time); return 1; }
int an_setCurrentTime(lua_State* L) {
    auto* a = animator(L);
    a->time = num(L, 2);
    RT(L).applyAnimator(a);
    return 0;
}
int an_advanceCurrentTime(lua_State* L) {
    auto* a = animator(L);
    RT(L).advanceAnimator(a, num(L, 2), true);
    return 0;
}
int an_getDuration(lua_State* L) {
    const SceneAnimation* sa = RT(L).resources().sceneAnimation(animator(L)->animationId);
    lua_pushnumber(L, sa ? sa->duration : 0);
    return 1;
}
const luaL_Reg kAnimator[] = {
    {"create", c_create<CompType::Animator>}, {"setSceneAnimation", an_setSceneAnimation},
    {"getSceneAnimation", an_getSceneAnimation}, {"play", an_play}, {"stop", an_stop}, {"pause", an_stop},
    {"isStopped", an_isStopped}, {"isRunning", an_isRunning}, {"isPlaying", an_isRunning},
    {"setLoop", an_setLoop}, {"isLooped", an_isLooped}, {"setSpeed", an_setSpeed}, {"getSpeed", an_getSpeed},
    {"getCurrentTime", an_getCurrentTime}, {"setCurrentTime", an_setCurrentTime},
    {"advanceCurrentTime", an_advanceCurrentTime}, {"getDuration", an_getDuration}, {nullptr, nullptr}};

const luaL_Reg kCamera[] = {
    {"setClearColor", cam_setClearColor}, {"getClearColor", cam_getClearColor},
    {"setClearScreen", cam_setClearScreen}, {"setCategoryMask", cam_setCategoryMask},
    {"getCategoryMask", cam_getCategoryMask},
    {"getTargetSize", cam_getTargetSize}, {"worldToScreenPosition", cam_worldToScreen},
    {"screenToWorldPosition", cam_screenToWorld}, {"getTargetView", cam_getTargetView},
    {"getFrontCameraRenderingAtViewPoint", cam_front}, {"getTargetScreen", cam_getTargetScreen},
    {nullptr, nullptr}};
const luaL_Reg kScript[] = {{"create", c_create<CompType::Script>}, {nullptr, nullptr}};

// COMPONENT_TYPE_* values are CompType + 1 (0 = invalid).
int g_createWorldNode(lua_State* L) {
    Node* n = RT(L).createNode(luaL_optstring(L, 1, ""));
    pushObject(L, n);
    return 1;
}
int g_createComponentFromType(lua_State* L) {
    int t = (int)luaL_checknumber(L, 1) - 1;
    if (t < 0 || t >= (int)CompType::Unknown) {
        lua_pushnil(L);
        return 1;
    }
    pushObject(L, RT(L).createComponent((CompType)t));
    return 1;
}
int g_addNewComponentToNode(lua_State* L) {
    Node* n = checkNode(L, 1);
    int t = (int)luaL_checknumber(L, 2) - 1;
    if (t < 0 || t >= (int)CompType::Unknown) {
        lua_pushnil(L);
        return 1;
    }
    Component* c = RT(L).createComponent((CompType)t);
    RT(L).attachComponent(n, c);
    pushObject(L, c);
    return 1;
}

}  // namespace

void registerWorldApi(lua_State* L) {
    lua_register(L, "createWorldNode", g_createWorldNode);
    lua_register(L, "createComponentFromType", g_createComponentFromType);
    lua_register(L, "addNewComponentToNode", g_addNewComponentToNode);
    static const char* kTypeConsts[] = {"COMPONENT_TYPE_SPRITE", "COMPONENT_TYPE_ANIMATED_SPRITE",
                                        "COMPONENT_TYPE_TEXTURE", "COMPONENT_TYPE_LABEL",
                                        "COMPONENT_TYPE_SOUND", "COMPONENT_TYPE_CLICKABLE",
                                        "COMPONENT_TYPE_CAMERA", "COMPONENT_TYPE_SCRIPT",
                                        "COMPONENT_TYPE_ANIMATOR"};
    for (int i = 0; i < (int)CompType::Unknown; ++i) setConstant(L, kTypeConsts[i], i + 1);
    setConstant(L, "COMPONENT_TYPE_INVALID", 0);
    defineClass(L, "Object", nullptr, kObject);
    defineClass(L, "WorldNode", "Object", kWorldNode);
    defineClass(L, "Component", "Object", kComponent);
    defineClass(L, "VisualComponent", "Component", kVisual);
    defineClass(L, "SpriteComponent", "VisualComponent", kSprite);
    defineClass(L, "AnimatedSpriteComponent", "VisualComponent", kAnim);
    defineClass(L, "TextureComponent", "VisualComponent", kTexture);
    defineClass(L, "LabelComponent", "VisualComponent", kLabel);
    defineClass(L, "SoundComponent", "Component", kSound);
    defineClass(L, "ClickableComponent", "Component", kClickable);
    defineClass(L, "CameraComponent", "Component", kCamera);
    defineClass(L, "ScriptComponent", "Component", kScript);
    defineClass(L, "AnimatorComponent", "Component", kAnimator);
}

}  // namespace oc::clover
