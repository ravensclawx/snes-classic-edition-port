#pragma once
// Scene graph for "bootapp" content: a tree of WorldNodes, each with native
// components and an optional Lua script class (scriptType).
//
// Coordinates: world space is y-up with the origin at the view center.
// A node transform is a row-major 2x3 affine [a, b, tx, c, d, ty]:
//   x' = a*x + b*y + tx,  y' = c*x + d*y + ty
#include "gfx/renderer.h"

#include <nlohmann/json.hpp>

#include <cmath>
#include <memory>
#include <string>
#include <array>
#include <map>
#include <unordered_map>
#include <vector>

namespace oc::clover {

using json = nlohmann::json;

struct Affine {
    float a = 1, b = 0, tx = 0, c = 0, d = 1, ty = 0;

    static Affine fromJson(const json& j);
    Affine operator*(const Affine& o) const {  // this ∘ o
        return {a * o.a + b * o.c, a * o.b + b * o.d, a * o.tx + b * o.ty + tx,
                c * o.a + d * o.c, c * o.b + d * o.d, c * o.tx + d * o.ty + ty};
    }
    void apply(float x, float y, float& ox, float& oy) const {
        ox = a * x + b * y + tx;
        oy = c * x + d * y + ty;
    }
    Affine inverse() const;
    // Decomposition for get/setLocalScale/Rotation (no skew assumed).
    float scaleX() const { return std::sqrt(a * a + c * c); }
    float scaleY() const { return std::sqrt(b * b + d * d); }
    float rotation() const { return std::atan2(c, a); }
    static Affine compose(float x, float y, float rot, float sx, float sy);
};

enum class CompType : uint8_t {
    Sprite, AnimatedSprite, Texture, Label, Sound, Clickable, Camera, Script, Animator, Unknown
};
const char* compTypeName(CompType t);
CompType compTypeFromName(const std::string& s);

struct Node;

// Shared base of nodes and components: a handle for Lua and a Lua table ref.
struct Object {
    uint32_t handle = 0;
    int luaRef = -2;  // LUA_NOREF
    std::string id;           // scene-file id (unique within one instantiation)
    std::string scriptType;   // Lua class name or native type name
    json properties;          // raw scene properties (refs resolved at bind time)
    bool dead = false;
    bool started = false;
    bool live = false;        // in the world tree (start has run / will run)
    virtual ~Object() = default;
    virtual bool isNode() const { return false; }
};

struct Component : Object {
    CompType type = CompType::Unknown;
    Node* owner = nullptr;
    bool enabled = true;
    json data;  // full scene JSON for fields not modeled below
};

struct VisualComp : Component {
    Color color;
    int layer = 0;
    int zIndex = 0;
    bool visible = true;
    bool hFlip = false, vFlip = false;
    bool nearest = false;
    std::string material;  // ShaderResource id ("" = plain)
    // Engine enum (from main): 0 MODULATE, 1 PREMULTIPLY, 2 ADDITIVE, 3 OVERLAY,
    // 4 SUBTRACT, 5 NOBLEND, 6 MULTIPLY. Only 1 (labels) and 3 (black row
    // panels, a no-op over the scene) occur; 3 is drawn additive for now.
    int blendMode = 0;
    std::map<std::string, std::array<float, 4>> uniforms;
};

struct SpriteComp : VisualComp {
    std::string spriteId;
    bool hasSize = false;
    float w = 0, h = 0;
};

struct TextureComp : VisualComp {
    std::string textureId;           // resource id ("" = solid colour quad)
    float w = 0, h = 0;
    float pivotX = 0.5f, pivotY = 0.5f;
    float uvOffX = 0, uvOffY = 0, uvRepX = 1, uvRepY = 1;
    int wrapU = 0, wrapV = 0;  // 0 repeat, 1 mirrored repeat, 2/3 clamp
};

struct AnimSpriteComp : VisualComp {
    std::string animationId;
    bool looped = true;
    bool playing = true;
    bool autoUpdate = true;
    float speed = 1;
    double timeMs = 0;
    bool hasSize = false;
    float w = 0, h = 0;
};

struct LabelComp : VisualComp {
    std::string text;        // raw text (setText)
    std::string stringId;    // localized id (setTextFromStringId / "@ID"); wins over text
    std::string fontResource;
    std::string alignment, hAnchor, vAnchor;
    bool wordWrap = false;
    float wrapWidth = 0;
    float lineHeightOffset = 0, charSpacing = 0;
    float scaleX = 1, scaleY = 1;
    std::unordered_map<std::string, std::string> localVars;
    bool hasShadow = false;
    Color shadowColor{0, 0, 0, 1};
    float shadowX = 0, shadowY = 0;
    Color gradTop, gradBottom;
    bool monospaced = false;
    float textOffX = 0, textOffY = 0;
};

struct SoundComp : Component {
    std::string soundId;
    int priority = 128;
    float volume = 1, pitch = 1, pan = 0;
    bool loop = false, autoPlay = false, stopWhenDisabled = false;
    uint32_t voice = 0;
};

struct ClickableComp : Component {
    float boxW = 0, boxH = 0, cx = 0, cy = 0;
    int zIndex = 0;
    int layer = 0;
    int listenerRef = -2;
};

// Plays a SceneAnimation (layout/*.sceneanimation) on the nodes under its own.
struct AnimatorComp : Component {
    std::string animationId;
    bool looped = true;
    bool playing = true;
    float speed = 1;
    double time = 0;  // seconds
    bool dirty = true;  // pose not applied for the current time yet
};

struct CameraComp : Component {
    Color clearColor{0, 0, 0, 1};
    bool clearScreen = true;
    int order = 0;
    std::string targetView;
    std::string renderTarget;  // RenderTargetResource id ("" = the screen)
    uint32_t categoryMask = 0xffffffffu;
    int targetScreen = 0;
};

struct Node : Object {
    std::string name;
    Affine local;
    Color color;
    int zIndex = 0;
    uint32_t category = 0;
    bool enabled = true;
    bool visible = true;
    bool clips = false;     // cut what's under it to clipRect
    float clipRect[4] = {}; // left, top, right, bottom in its own space (y-up)
    Node* parent = nullptr;
    float trsRot = 0, trsSx = 1, trsSy = 1;
    bool trsSet = false;
    std::vector<std::unique_ptr<Node>> children;
    std::vector<std::unique_ptr<Component>> components;
    bool isNode() const override { return true; }

    Affine world() const { return parent ? parent->world() * local : local; }
    // Rotation and scale of `local`. Kept as last set, so a negative scale
    // (a flip) survives: the matrix alone can't tell -1,1 from a half turn.
    void getTRS(float& rot, float& sx, float& sy) const;
    void setTRS(float rot, float sx, float sy);
    bool activeInHierarchy() const { return enabled && (!parent || parent->activeInHierarchy()); }
    Node* childByName(const std::string& n) const;
    Component* component(CompType t, size_t nth = 0) const;
};

// Owns every live Object by handle so Lua can hold safe references.
class Registry {
public:
    uint32_t add(Object* o);
    void remove(Object* o);
    Object* get(uint32_t h) const {
        auto it = objects_.find(h);
        return it == objects_.end() ? nullptr : it->second;
    }

private:
    std::unordered_map<uint32_t, Object*> objects_;
    uint32_t next_ = 1;
};

// Result of instantiating a scene file: the root plus a map from the file's ids
// to the new objects, used to resolve WorldNode/Component property refs.
struct Instance {
    std::unique_ptr<Node> root;
    std::unordered_map<std::string, Object*> byId;
};

Instance instantiate(const json& scene, Registry& reg);
// Build one component from scene JSON (also used by X.create() with {"type": ...}).
std::unique_ptr<Component> makeComponent(const json& j);
void destroyTree(Node* n, Registry& reg);

}  // namespace oc::clover
