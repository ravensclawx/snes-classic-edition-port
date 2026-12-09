#pragma once
// Runs the NES Classic menu (clover-ui) the way ReedPlayer-Clover does:
// registers the native API, runs the --script globals, the init.json scripts
// in order, then makes the default scene live and updates/draws it until the
// scripts call Application.exit().
#include "clover/font.h"
#include "clover/resources.h"
#include "clover/scene.h"
#include "clover/scene_render.h"
#include "platform/audio.h"
#include "platform/input.h"
#include "script/lua.h"

#include <nlohmann/json.hpp>

#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace oc::clover {

// A resource as seen from Lua: one interned table per id.
struct ResObj {
    std::string id, type;
    bool linked = false;
    bool error = false;
    int luaRef = -2;
};

struct BootConfig {
    std::string bootappDir;              // .../usr/share/clover-ui
    std::string saveDir;                 // where Save.* files live
    std::vector<std::string> scripts;    // --script chunks, in order
    std::vector<std::string> scriptFiles;  // --script-file paths
    // Console paths the scripts hardcode -> host paths (prefix match).
    std::vector<std::pair<std::string, std::string>> pathMap;
    // Load /scripts/... from here instead of the bootapp (decompiled
    // sources, for LuaJIT 2.1 builds that can't run the 2.0 bytecode).
    std::string scriptRoot;
    std::string language = "en";         // Localization locale
    int region = 1;                      // PLATFORM_REGION_*
};

class Runtime : public LabelSource {
public:
    Runtime(Renderer& gfx, Input& input, Audio& audio)
        : gfx_(gfx), input_(input), audio_(audio), sceneRenderer_(res_) {}
    ~Runtime() override;

    bool boot(const BootConfig& cfg);
    void update(double dt);
    void render();

    // --- services for the bindings ---------------------------------------
    lua_State* L() { return active_ ? active_ : L_; }
    void setActive(lua_State* L) { active_ = L; }
    Registry& registry() { return registry_; }
    Resources& resources() { return res_; }
    Renderer& gfx() { return gfx_; }
    Input& input() { return input_; }
    Audio& audio() { return audio_; }
    const BootConfig& config() const { return cfg_; }
    double time() const { return time_; }

    // Application.exit(): the frame loop ends and the host reads the command file.
    void requestExit() { exit_ = true; }
    bool exitRequested() const { return exit_; }
    // Window closed / host shutdown: run the script's exit handler if any.
    bool runExitHandler();
    int exitHandlerRef = -2, exitHandlerSelf = -2;

    Node* createNode(const std::string& name = "");
    Component* createComponent(CompType t);
    Node* instantiateScene(const std::string& sceneId);  // floating, injected, not started
    void addChild(Node* parent, Node* child);
    void removeChild(Node* child);
    void destroyNode(Node* n);
    void attachComponent(Node* n, Component* c);
    void detachComponent(Component* c);
    void destroyComponent(Component* c);
    void bindObject(Object* obj, int classIdx = 0);

    // Resources
    ResObj* resource(const std::string& id, bool linked);
    void pushResource(const std::string& id, bool linked);
    ResObj* toResource(int idx);
    bool linkResource(ResObj& r);
    // A runtime resource for a host file (createImageFromPath & co).
    std::string hostResource(const std::string& type, const std::string& hostPath);

    // Text
    const Font* font(const std::string& fontResourceId) override;
    std::vector<TextItem> labelItems(const LabelComp& l) override;
    std::string text(const std::string& id) const;
    std::string labelText(const LabelComp& l) const;
    bool setLocale(const std::string& language, int region);
    const std::string& language() const { return language_; }
    int region() const { return region_; }

    bool callMethod(Object* obj, const char* method, int nargs);
    // Scene animations: move an animator's clock (looping or stopping at the
    // end) and pose its nodes for the current time.
    void advanceAnimator(AnimatorComp* a, double dt, bool force = false);
    void applyAnimator(AnimatorComp* a);
    void defer(std::function<void()> fn) { deferred_.push_back(std::move(fn)); }

    struct SaveHandle {
        std::string path;
        size_t size;
    };
    std::unordered_map<int, SaveHandle> saveHandles;
    int nextSaveHandle = 1;
    std::string savePath(const std::string& virt) const;

private:
    void registerApi();
    void injectProperties(Instance& inst);
    void pushProperty(Instance& inst, const nlohmann::json& prop);
    void makeLive(Node* n);
    void startObject(Object* o);
    void stopSubtree(Node* n);
    void releaseTree(Node* n);
    std::unique_ptr<Node> takeNode(Node* n);
    std::unique_ptr<Component> takeComponent(Component* c);
    void collectUpdates(Node* n, double dt, std::vector<uint32_t>& out);
    bool runChunk(const std::string& code, const std::string& name);

    Renderer& gfx_;
    Input& input_;
    Audio& audio_;
    Resources res_;
    Registry registry_;
    SceneRenderer sceneRenderer_;
    lua_State* L_ = nullptr;
    lua_State* active_ = nullptr;
    BootConfig cfg_;

    std::unique_ptr<Node> root_;
    std::vector<std::unique_ptr<Node>> floatingNodes_;
    std::vector<std::unique_ptr<Component>> floatingComps_;

    std::unordered_map<std::string, ResObj> resObjs_;
    int runtimeResources_ = 0;
    std::map<std::string, std::unique_ptr<Font>> fonts_;
    nlohmann::json strings_;
    std::vector<std::string> localeFormats_;
    std::string localizationRoot_, localizationFile_;
    std::string language_ = "en";
    int region_ = 1;
    std::deque<std::function<void()>> deferred_;

    bool exit_ = false;
    double time_ = 0;
};

// Bindings (bind_*.cpp)
void registerWorldApi(lua_State* L);
void registerResourceApi(lua_State* L);
void registerSystemApi(lua_State* L);

// Apply BootConfig::pathMap.
std::string remapPath(const Runtime& rt, const std::string& path);

// Region constant <-> folder name ("usa", "eur", "jpn").
const char* regionFolder(int region);

}  // namespace oc::clover
