// Input, Save, FileUtils, Localization, Application, JSON and constants, as
// the NES Classic menu scripts use them.
#include "clover/bind.h"
#include "clover/runtime.h"

#include <cmath>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace fs = std::filesystem;

namespace oc::clover {

namespace {

using json = nlohmann::json;
Runtime& RT(lua_State* L) { return runtime(L); }

// ---------------------------------------------------------------- input

enum {
    DEV_GAME = 100, DEV_GAME_1 = 101,  // GAME_DEVICE, GAME_DEVICE_1..4
    DEV_KEYBOARD = 200, DEV_TOUCH = 300, DEV_MOUSE = 400,
};
enum {
    C_A = 1, C_B, C_X, C_Y, C_START, C_SELECT, C_GUIDE, C_UP, C_DOWN, C_LEFT, C_RIGHT,
    C_AXIS_X, C_AXIS_Y, C_RAXIS_X, C_RAXIS_Y, C_LSTICK, C_RSTICK, C_LSHOULDER, C_RSHOULDER,
    C_LTRIGGER_AXIS, C_RTRIGGER_AXIS,
    C_TOUCHED = 40, C_TOUCH_X, C_TOUCH_Y,
    K_VOLUME_UP = 60, K_VOLUME_DOWN,
};

float controlValue(const Input& in, int player, int control, bool prev) {
    auto btn = [&](Btn b) -> float { return (prev ? in.prevDown(b, player) : in.down(b, player)) ? 1.f : 0.f; };
    auto ax = [&](Axis a) { return prev ? in.axisPrev(a, player) : in.axis(a, player); };
    switch (control) {
    case C_A: return btn(Btn::A);
    case C_B: return btn(Btn::B);
    case C_X: return btn(Btn::X);
    case C_Y: return btn(Btn::Y);
    case C_START: return btn(Btn::Plus);
    case C_SELECT: return btn(Btn::Minus);
    case C_GUIDE: return btn(Btn::Home);
    case C_UP: return btn(Btn::Up);
    case C_DOWN: return btn(Btn::Down);
    case C_LEFT: return btn(Btn::Left);
    case C_RIGHT: return btn(Btn::Right);
    case C_AXIS_X: return ax(Axis::LX);
    case C_AXIS_Y: return -ax(Axis::LY);  // scripts expect +Y up
    case C_RAXIS_X: return ax(Axis::RX);
    case C_RAXIS_Y: return -ax(Axis::RY);
    case C_LSTICK: return btn(Btn::LStick);
    case C_RSTICK: return btn(Btn::RStick);
    case C_LSHOULDER: return btn(Btn::L);
    case C_RSHOULDER: return btn(Btn::R);
    case C_LTRIGGER_AXIS: return ax(Axis::LT);
    case C_RTRIGGER_AXIS: return ax(Axis::RT);
    default: return 0;
    }
}

int in_getStateImpl(lua_State* L, bool prev) {
    int dev = (int)luaL_optnumber(L, 1, 0), control = (int)luaL_optnumber(L, 2, 0);
    const Input& in = RT(L).input();
    float v = 0;
    if (dev == DEV_GAME) {
        for (int i = 0; i < kMaxPlayers; ++i) {
            float x = controlValue(in, i, control, prev);
            if (std::fabs(x) > std::fabs(v)) v = x;
        }
    } else if (dev >= DEV_GAME_1 && dev < DEV_GAME_1 + kMaxPlayers) {
        v = controlValue(in, dev - DEV_GAME_1, control, prev);
    }
    lua_pushnumber(L, v);
    return 1;
}
int in_getState(lua_State* L) { return in_getStateImpl(L, false); }
int in_getPreviousState(lua_State* L) { return in_getStateImpl(L, true); }
int in_isConnected(lua_State* L) {
    int dev = (int)luaL_optnumber(L, 1, 0);
    bool on = dev == DEV_GAME || dev == DEV_KEYBOARD ||
              (dev >= DEV_GAME_1 && dev < DEV_GAME_1 + kMaxPlayers && RT(L).input().connected(dev - DEV_GAME_1));
    lua_pushboolean(L, on);
    return 1;
}

// ---------------------------------------------------------------- Save
// Save.create(path, size) -> handle; read/write/remove(owner._ptr, handle, ...)
// complete on the next frame with owner:onSaveActionDone(handle, result, data, size).

int sv_exist(lua_State* L) {
    std::error_code ec;
    lua_pushboolean(L, fs::is_regular_file(RT(L).savePath(luaL_checkstring(L, 1)), ec));
    return 1;
}
int sv_create(lua_State* L) {
    Runtime& rt = RT(L);
    int h = rt.nextSaveHandle++;
    rt.saveHandles[h] = {luaL_checkstring(L, 1), (size_t)luaL_optnumber(L, 2, 0)};
    lua_pushinteger(L, h);
    return 1;
}
int sv_release(lua_State* L) {
    RT(L).saveHandles.erase((int)luaL_optnumber(L, 1, 0));
    lua_pushboolean(L, 1);
    return 1;
}

void complete(Runtime& rt, uint32_t owner, int handle, int result, std::string data, bool hasData) {
    rt.defer([&rt, owner, handle, result, data = std::move(data), hasData] {
        Object* o = rt.registry().get(owner);
        if (!o) return;
        lua_State* L = rt.L();
        lua_pushinteger(L, handle);
        lua_pushinteger(L, result);
        if (hasData) lua_pushlstring(L, data.data(), data.size());
        else lua_pushnil(L);
        lua_pushnumber(L, (double)data.size());
        rt.callMethod(o, "onSaveActionDone", 4);
    });
}

int sv_read(lua_State* L) {
    Runtime& rt = RT(L);
    Object* owner = toObject(L, 1);
    int h = (int)luaL_checknumber(L, 2);
    auto it = rt.saveHandles.find(h);
    std::string data;
    bool ok = false;
    if (it != rt.saveHandles.end()) {
        std::ifstream f(rt.savePath(it->second.path), std::ios::binary);
        if (f) {
            std::stringstream ss;
            ss << f.rdbuf();
            data = ss.str();
            ok = true;
        }
    }
    if (owner) complete(rt, owner->handle, h, ok ? 0 : 1, data, ok);
    return 0;
}
int sv_write(lua_State* L) {
    Runtime& rt = RT(L);
    Object* owner = toObject(L, 1);
    int h = (int)luaL_checknumber(L, 2);
    size_t n = 0;
    const char* data = luaL_optlstring(L, 3, "", &n);
    auto it = rt.saveHandles.find(h);
    bool ok = false;
    if (it != rt.saveHandles.end()) {
        fs::path p = rt.savePath(it->second.path);
        std::error_code ec;
        fs::create_directories(p.parent_path(), ec);
        fs::path tmp = p;
        tmp += ".tmp";
        {
            std::ofstream f(tmp, std::ios::binary);
            ok = (bool)f.write(data, (std::streamsize)n);
        }
        // Horizon won't rename over an existing file.
        if (ok) fs::remove(p, ec), fs::rename(tmp, p, ec), ok = !ec;
    }
    if (owner) complete(rt, owner->handle, h, ok ? 0 : 1, {}, false);
    return 0;
}
int sv_remove(lua_State* L) {
    Runtime& rt = RT(L);
    Object* owner = toObject(L, 1);
    int h = (int)luaL_checknumber(L, 2);
    auto it = rt.saveHandles.find(h);
    std::error_code ec;
    if (it != rt.saveHandles.end()) fs::remove(rt.savePath(it->second.path), ec);
    if (owner) complete(rt, owner->handle, h, 0, {}, false);
    return 0;
}

// ---------------------------------------------------------------- files

std::string cleanup(const std::string& in) {
    std::string out;
    for (char c : in) {
        if (c == '\\') c = '/';
        if (c == '/' && !out.empty() && out.back() == '/') continue;
        out += c;
    }
    return out;
}
int fu_cleanupPath(lua_State* L) {
    lua_pushstring(L, cleanup(luaL_checkstring(L, 1)).c_str());
    return 1;
}
// A path argument, console paths mapped to host ones.
std::string P(lua_State* L, int i) { return remapPath(RT(L), luaL_checkstring(L, i)); }
int fu_fileExists(lua_State* L) {
    std::error_code ec;
    lua_pushboolean(L, fs::exists(P(L, 1), ec));
    return 1;
}
int result(lua_State* L, const std::error_code& ec) {
    if (!ec) {
        lua_pushboolean(L, 1);
        return 1;
    }
    lua_pushboolean(L, 0);
    lua_pushstring(L, ec.message().c_str());
    return 2;
}
int fu_copyFile(lua_State* L) {
    // A plain stream copy: libstdc++'s fs::copy_file needs syscalls that
    // Horizon (Switch) lacks.
    std::error_code ec;
    fs::path dst = P(L, 2);
    fs::create_directories(dst.parent_path(), ec);
    std::ifstream in(P(L, 1), std::ios::binary);
    bool ok = (bool)in;
    if (ok) {
        std::ofstream out(dst, std::ios::binary | std::ios::trunc);
        ok = (bool)(out << in.rdbuf()) && (bool)out.flush();
    }
    if (!ok) ec = std::make_error_code(std::errc::io_error);
    return result(L, ec);
}
int fu_deleteFile(lua_State* L) {
    std::error_code ec;
    fs::remove(P(L, 1), ec);
    return result(L, ec);
}
int fu_renameFile(lua_State* L) {
    std::error_code ec;
    fs::path dst = P(L, 2);
    fs::create_directories(dst.parent_path(), ec);
    fs::remove(dst, ec);  // Horizon won't rename over an existing file
    fs::rename(P(L, 1), dst, ec);
    return result(L, ec);
}
int fu_readFile(lua_State* L) {
    std::ifstream f(P(L, 1), std::ios::binary);
    if (!f) {
        lua_pushnil(L);
        return 1;
    }
    std::stringstream ss;
    ss << f.rdbuf();
    std::string s = ss.str();
    lua_pushlstring(L, s.data(), s.size());
    return 1;
}
int fu_mkdir(lua_State* L) {
    std::error_code ec;
    fs::create_directories(P(L, 1), ec);
    return result(L, ec);
}
int fu_deleteDirectory(lua_State* L) {
    std::error_code ec;
    fs::remove_all(P(L, 1), ec);
    return result(L, ec);
}
int listDir(lua_State* L, bool dirs, const char* ext) {
    std::vector<std::string> names;
    std::error_code ec;
    for (fs::directory_iterator i(P(L, 1), ec), end; !ec && i != end; i.increment(ec)) {
        const auto& e = *i;
        std::error_code e2;
        if (dirs != e.is_directory(e2)) continue;
        std::string n = e.path().filename().string();
        if (ext) {
            std::string x = e.path().extension().string();
            if (x.empty() || x.substr(1) != ext) continue;
        }
        names.push_back(n);
    }
    std::sort(names.begin(), names.end());
    lua_createtable(L, (int)names.size(), 0);
    for (size_t i = 0; i < names.size(); ++i) {
        lua_pushstring(L, names[i].c_str());
        lua_rawseti(L, -2, (int)i + 1);
    }
    return 1;
}
int fu_listDirectories(lua_State* L) { return listDir(L, true, nullptr); }
int fu_listDirectoryFiles(lua_State* L) { return listDir(L, false, nullptr); }
int fu_listDirectoryFilesByExt(lua_State* L) { return listDir(L, false, luaL_checkstring(L, 2)); }

// Recursive copy with plain streams (see fu_copyFile).
bool copyTree(const fs::path& from, const fs::path& to) {
    std::error_code ec;
    if (!fs::is_directory(from, ec)) return false;
    fs::create_directories(to, ec);
    for (fs::directory_iterator i(from, ec), end; !ec && i != end; i.increment(ec)) {
        std::error_code e2;
        fs::path dst = to / i->path().filename();
        if (i->is_directory(e2)) {
            if (!copyTree(i->path(), dst)) return false;
        } else {
            std::ifstream in(i->path(), std::ios::binary);
            std::ofstream out(dst, std::ios::binary | std::ios::trunc);
            if (!in || !(out << in.rdbuf()) || !out.flush()) {
                // An empty file copies as nothing read: still fine.
                if (fs::file_size(i->path(), e2) != 0) return false;
            }
        }
    }
    return !ec;
}
int fu_copyDirectory(lua_State* L) {
    lua_pushboolean(L, copyTree(P(L, 1), P(L, 2)));
    return 1;
}
// copyDirectoryAsync(from, to, callback, context): copies now, calls
// callback(job, ok, context) on the next update, as the console's worker would.
int fu_copyDirectoryAsync(lua_State* L) {
    bool ok = copyTree(P(L, 1), P(L, 2));
    Runtime& rt = RT(L);
    int cb = LUA_NOREF, ctx = LUA_NOREF;
    if (lua_isfunction(L, 3)) {
        lua_pushvalue(L, 3);
        cb = luaL_ref(L, LUA_REGISTRYINDEX);
        lua_pushvalue(L, 4);
        ctx = luaL_ref(L, LUA_REGISTRYINDEX);
    }
    static int job = 0;
    int id = ++job;
    if (cb != LUA_NOREF)
        rt.defer([&rt, cb, ctx, ok, id] {
            lua_State* L = rt.L();
            lua_rawgeti(L, LUA_REGISTRYINDEX, cb);
            lua_pushinteger(L, id);
            lua_pushboolean(L, ok);
            lua_rawgeti(L, LUA_REGISTRYINDEX, ctx);
            if (lua_pcall(L, 3, 0, 0) != 0) {
                std::fprintf(stderr, "[lua] copyDirectoryAsync callback: %s\n", lua_tostring(L, -1));
                lua_pop(L, 1);
            }
            luaL_unref(L, LUA_REGISTRYINDEX, cb);
            luaL_unref(L, LUA_REGISTRYINDEX, ctx);
        });
    lua_pushboolean(L, 1);
    return 1;
}
int fu_directoryExists(lua_State* L) {
    std::error_code ec;
    lua_pushboolean(L, fs::is_directory(P(L, 1), ec));
    return 1;
}
int fu_renameDirectory(lua_State* L) {
    std::error_code ec;
    fs::path dst = P(L, 2);
    fs::create_directories(dst.parent_path(), ec);
    ec.clear();
    fs::rename(P(L, 1), dst, ec);
    lua_pushboolean(L, !ec);
    return 1;
}

// ---------------------------------------------------------------- JSON

void pushJson(lua_State* L, const json& j) {
    switch (j.type()) {
    case json::value_t::null: lua_pushnil(L); break;
    case json::value_t::boolean: lua_pushboolean(L, j.get<bool>()); break;
    case json::value_t::number_integer:
    case json::value_t::number_unsigned:
    case json::value_t::number_float: lua_pushnumber(L, j.get<double>()); break;
    case json::value_t::string: lua_pushstring(L, j.get<std::string>().c_str()); break;
    case json::value_t::array:
        lua_createtable(L, (int)j.size(), 0);
        for (size_t i = 0; i < j.size(); ++i) {
            pushJson(L, j[i]);
            lua_rawseti(L, -2, (int)i + 1);
        }
        break;
    case json::value_t::object:
        lua_newtable(L);
        for (auto& [k, v] : j.items()) {
            pushJson(L, v);
            lua_setfield(L, -2, k.c_str());
        }
        break;
    default: lua_pushnil(L); break;
    }
}

json toJson(lua_State* L, int idx, int depth = 0) {
    idx = idx < 0 ? lua_gettop(L) + idx + 1 : idx;
    switch (lua_type(L, idx)) {
    case LUA_TBOOLEAN: return (bool)lua_toboolean(L, idx);
    case LUA_TNUMBER: {
        double d = lua_tonumber(L, idx);
        if (d == std::floor(d) && std::fabs(d) < 9e15) return (long long)d;
        return d;
    }
    case LUA_TSTRING: return std::string(lua_tostring(L, idx));
    case LUA_TLIGHTUSERDATA: return nullptr;  // JSON_NULL
    case LUA_TTABLE: {
        if (depth > 64) return nullptr;
        size_t n = lua_objlen(L, idx);
        size_t count = 0;
        lua_pushnil(L);
        while (lua_next(L, idx)) {
            ++count;
            lua_pop(L, 1);
        }
        lua_getglobal(L, "JSON_EMPTY_ARRAY");
        bool emptyArray = lua_rawequal(L, -1, idx);
        lua_pop(L, 1);
        if (emptyArray) return json::array();
        if (n > 0 && count == n) {
            json a = json::array();
            for (size_t i = 1; i <= n; ++i) {
                lua_rawgeti(L, idx, (int)i);
                a.push_back(toJson(L, -1, depth + 1));
                lua_pop(L, 1);
            }
            return a;
        }
        json o = json::object();
        lua_pushnil(L);
        while (lua_next(L, idx)) {
            lua_pushvalue(L, -2);
            const char* k = lua_tostring(L, -1);
            if (k && lua_type(L, -2) != LUA_TFUNCTION) o[k] = toJson(L, -2, depth + 1);
            lua_pop(L, 2);
        }
        return o;
    }
    default: return nullptr;
    }
}

int js_decode(lua_State* L) {
    json j = json::parse(luaL_checkstring(L, 1), nullptr, false);
    if (j.is_discarded()) {
        lua_pushnil(L);
        return 1;
    }
    pushJson(L, j);
    return 1;
}
int js_encode(lua_State* L) {
    lua_pushstring(L, toJson(L, 1).dump().c_str());
    return 1;
}

// ---------------------------------------------------------------- localization

int loc_getText(lua_State* L) {
    lua_pushstring(L, RT(L).text(luaL_checkstring(L, 1)).c_str());
    return 1;
}
// -> language, country, region
int loc_getLocale(lua_State* L) {
    Runtime& rt = RT(L);
    lua_pushstring(L, rt.language().c_str());
    lua_pushstring(L, "");
    lua_pushnumber(L, rt.region());
    return 3;
}
int loc_setLocale(lua_State* L) {
    RT(L).setLocale(luaL_checkstring(L, 1), (int)luaL_optnumber(L, 3, RT(L).region()));
    return 0;
}
int loc_noop(lua_State*) { return 0; }

// ---------------------------------------------------------------- Application

int app_exit(lua_State* L) {
    RT(L).requestExit();
    return 0;
}
int app_setExitHandler(lua_State* L) {
    Runtime& rt = RT(L);
    if (rt.exitHandlerRef != LUA_NOREF) luaL_unref(L, LUA_REGISTRYINDEX, rt.exitHandlerRef);
    if (rt.exitHandlerSelf != LUA_NOREF) luaL_unref(L, LUA_REGISTRYINDEX, rt.exitHandlerSelf);
    rt.exitHandlerRef = rt.exitHandlerSelf = LUA_NOREF;
    if (lua_isfunction(L, 1)) {
        lua_pushvalue(L, 1);
        rt.exitHandlerRef = luaL_ref(L, LUA_REGISTRYINDEX);
        if (!lua_isnoneornil(L, 2)) {
            lua_pushvalue(L, 2);
            rt.exitHandlerSelf = luaL_ref(L, LUA_REGISTRYINDEX);
        }
    }
    return 0;
}
int app_resetExitHandler(lua_State* L) {
    lua_settop(L, 0);
    return app_setExitHandler(L);
}
// Path inside the bootapp's resources folder.
int app_getDataPath(lua_State* L) {
    std::string rel = luaL_optstring(L, 1, "");
    lua_pushstring(L, (RT(L).resources().root() + "/" + rel).c_str());
    return 1;
}
int app_noop(lua_State*) { return 0; }
// The MCP's transition eventfds: we pass -1, so these are never really used.
int app_eventFd(lua_State* L) {
    lua_pushinteger(L, -1);
    return 1;
}
// os.rename / os.remove with console paths mapped, like io.open.
int os_rename(lua_State* L) {
    std::string a = remapPath(RT(L), luaL_checkstring(L, 1)), b = remapPath(RT(L), luaL_checkstring(L, 2));
    std::error_code ec;
    fs::remove(b, ec);  // Horizon won't rename over an existing file
    ec.clear();
    fs::rename(a, b, ec);
    if (ec) {
        lua_pushnil(L);
        lua_pushstring(L, ec.message().c_str());
        return 2;
    }
    lua_pushboolean(L, 1);
    return 1;
}
int os_remove(lua_State* L) {
    std::error_code ec;
    bool ok = fs::remove(remapPath(RT(L), luaL_checkstring(L, 1)), ec);
    if (!ok) {
        lua_pushnil(L);
        lua_pushstring(L, ec ? ec.message().c_str() : "No such file or directory");
        return 2;
    }
    lua_pushboolean(L, 1);
    return 1;
}

int g_getScreenSize(lua_State* L) {
    lua_pushnumber(L, kCanvasW);
    lua_pushnumber(L, kCanvasH);
    return 2;
}

void setTable(lua_State* L, const char* name, const luaL_Reg* fns) { addFunctions(L, name, fns); }

// io.open with console paths mapped to host paths.
int io_open(lua_State* L) {
    std::string path = remapPath(RT(L), luaL_checkstring(L, 1));
    if (path.find('/') != std::string::npos) {
        std::error_code ec;
        const char* mode = luaL_optstring(L, 2, "r");
        if (mode[0] == 'w' || mode[0] == 'a') fs::create_directories(fs::path(path).parent_path(), ec);
    }
    lua_pushvalue(L, lua_upvalueindex(1));
    lua_pushstring(L, path.c_str());
    lua_pushvalue(L, 2);
    lua_call(L, 2, LUA_MULTRET);
    return lua_gettop(L) - 2;
}

}  // namespace

std::string remapPath(const Runtime& rt, const std::string& path) {
    for (auto& [from, to] : rt.config().pathMap)
        if (path.rfind(from, 0) == 0) return to + path.substr(from.size());
    return path;
}

void registerSystemApi(lua_State* L) {
    static const luaL_Reg input[] = {{"getState", in_getState}, {"getPreviousState", in_getPreviousState},
                                     {"isConnected", in_isConnected}, {nullptr, nullptr}};
    static const luaL_Reg save[] = {{"exist", sv_exist}, {"create", sv_create}, {"release", sv_release},
                                    {"read", sv_read}, {"write", sv_write}, {"remove", sv_remove},
                                    {"delete", sv_remove}, {nullptr, nullptr}};
    static const luaL_Reg fileutils[] = {
        {"cleanupPath", fu_cleanupPath}, {"fileExists", fu_fileExists}, {"copyFile", fu_copyFile},
        {"deleteFile", fu_deleteFile}, {"renameFile", fu_renameFile}, {"readFile", fu_readFile},
        {"mkdir", fu_mkdir}, {"deleteDirectory", fu_deleteDirectory},
        {"listDirectories", fu_listDirectories}, {"listDirectoryFiles", fu_listDirectoryFiles},
        {"listDirectoryFilesByExt", fu_listDirectoryFilesByExt}, {"copyDirectory", fu_copyDirectory},
        {"copyDirectoryAsync", fu_copyDirectoryAsync}, {"createDirectory", fu_mkdir},
        {"directoryExists", fu_directoryExists}, {"renameDirectory", fu_renameDirectory}, {nullptr, nullptr}};
    static const luaL_Reg loc[] = {{"getText", loc_getText}, {"getLocale", loc_getLocale},
                                   {"getUserLocale", loc_getLocale}, {"setLocale", loc_setLocale},
                                   {"reloadStrings", loc_noop}, {"useUserLocale", loc_noop}, {nullptr, nullptr}};
    static const luaL_Reg app[] = {{"exit", app_exit}, {"setExitHandler", app_setExitHandler},
                                   {"resetExitHandler", app_resetExitHandler}, {"getDataPath", app_getDataPath},
                                   {"setMaxFPS", app_noop}, {"skipDraw", app_noop},
                                   {"eventFdRead", app_eventFd}, {"eventFdWrite", app_eventFd}, {nullptr, nullptr}};

    setTable(L, "Input", input);
    setTable(L, "Save", save);
    setTable(L, "FileUtils", fileutils);
    setTable(L, "Localization", loc);
    setTable(L, "Application", app);
    lua_register(L, "jsonDecode", js_decode);
    lua_register(L, "jsonEncode", js_encode);
    lua_register(L, "getScreenSize", g_getScreenSize);
    lua_settop(L, 0);
    lua_getglobal(L, "io");
    lua_getfield(L, 1, "open");
    lua_pushcclosure(L, io_open, 1);
    lua_setfield(L, 1, "open");
    lua_settop(L, 0);
    lua_getglobal(L, "os");
    lua_pushcfunction(L, os_rename);
    lua_setfield(L, 1, "rename");
    lua_pushcfunction(L, os_remove);
    lua_setfield(L, 1, "remove");
    lua_settop(L, 0);
    lua_pushlightuserdata(L, nullptr);
    lua_setglobal(L, "JSON_NULL");
    lua_newtable(L);
    lua_setglobal(L, "JSON_EMPTY_ARRAY");

    struct K { const char* n; double v; };
    static const K consts[] = {
        {"GAME_DEVICE", DEV_GAME}, {"GAME_DEVICE_1", DEV_GAME_1}, {"GAME_DEVICE_2", DEV_GAME_1 + 1},
        {"GAME_DEVICE_3", DEV_GAME_1 + 2}, {"GAME_DEVICE_4", DEV_GAME_1 + 3},
        {"PAD_DEVICE", DEV_GAME}, {"JOYSTICK_DEVICE", DEV_GAME}, {"JOYSTICK_DEVICE_1", DEV_GAME_1},
        {"JOYSTICK_DEVICE_2", DEV_GAME_1 + 1}, {"KEYBOARD_DEVICE", DEV_KEYBOARD}, {"TOUCH_DEVICE", DEV_TOUCH},
        {"MOUSE_DEVICE", DEV_MOUSE},
        {"GAMEPAD_A", C_A}, {"GAMEPAD_B", C_B}, {"GAMEPAD_X", C_X}, {"GAMEPAD_Y", C_Y},
        {"GAMEPAD_START", C_START}, {"GAMEPAD_SELECT", C_SELECT}, {"GAMEPAD_GUIDE", C_GUIDE},
        {"GAMEPAD_PAD_UP", C_UP}, {"GAMEPAD_PAD_DOWN", C_DOWN}, {"GAMEPAD_PAD_LEFT", C_LEFT},
        {"GAMEPAD_PAD_RIGHT", C_RIGHT}, {"GAMEPAD_AXIS_X", C_AXIS_X}, {"GAMEPAD_AXIS_Y", C_AXIS_Y},
        {"GAMEPAD_RAXIS_X", C_RAXIS_X}, {"GAMEPAD_RAXIS_Y", C_RAXIS_Y}, {"GAMEPAD_LEFT_STICK", C_LSTICK},
        {"GAMEPAD_RIGHT_STICK", C_RSTICK}, {"GAMEPAD_LEFT_TRIGGER", C_LSHOULDER},
        {"GAMEPAD_RIGHT_TRIGGER", C_RSHOULDER},
        {"BUTTON_A", C_A}, {"BUTTON_B", C_B}, {"BUTTON_X", C_X}, {"BUTTON_Y", C_Y},
        {"BUTTON_START", C_START}, {"BUTTON_SELECT", C_SELECT}, {"BUTTON_GUIDE", C_GUIDE},
        {"BUTTON_LEFT_STICK", C_LSTICK}, {"BUTTON_RIGHT_STICK", C_RSTICK},
        {"BUTTON_LEFT_TRIGGER", C_LSHOULDER}, {"BUTTON_RIGHT_TRIGGER", C_RSHOULDER},
        {"DPAD_UP", C_UP}, {"DPAD_DOWN", C_DOWN}, {"DPAD_LEFT", C_LEFT}, {"DPAD_RIGHT", C_RIGHT},
        {"AXIS_LEFT_TRIGGER", C_LTRIGGER_AXIS}, {"AXIS_RIGHT_TRIGGER", C_RTRIGGER_AXIS},
        {"TOUCH_TOUCHED", C_TOUCHED}, {"TOUCH_X", C_TOUCH_X}, {"TOUCH_Y", C_TOUCH_Y},
        {"KEYBOARD_KEY_VOLUME_UP", K_VOLUME_UP}, {"KEYBOARD_KEY_VOLUME_DOWN", K_VOLUME_DOWN},
        {"PLATFORM_REGION_UNKNOWN", 0}, {"PLATFORM_REGION_AMERICA", 1}, {"PLATFORM_REGION_EUROPE", 2},
        {"PLATFORM_REGION_AUSTRALIA", 3}, {"PLATFORM_REGION_JAPAN", 4},
        {"SCREEN_ID_0", 0}, {"SCREEN_ID_1", 1},
        {"BLEND_MODULATE", 0}, {"BLEND_PREMULTIPLY", 1}, {"BLEND_ADDITIVE", 2}, {"BLEND_OVERLAY", 3},
        {"BLEND_SUBTRACT", 4}, {"BLEND_NOBLEND", 5},
        {"TEXTLAYOUT_HLEFT", 1}, {"TEXTLAYOUT_HCENTER", 2}, {"TEXTLAYOUT_HRIGHT", 4},
        {"TEXTLAYOUT_VTOP", 8}, {"TEXTLAYOUT_VCENTER", 16}, {"TEXTLAYOUT_VBOTTOM", 32},
        {"TEXTLAYOUT_VBASELINE", 64}, {"TEXTLAYOUT_ALIGNLEFT", 128}, {"TEXTLAYOUT_ALIGNCENTER", 256},
        {"TEXTLAYOUT_ALIGNRIGHT", 512}, {"TEXTLAYOUT_ALIGNJUSTIFY", 1024}, {"TEXTLAYOUT_MONOSPACED", 2048},
        {"CLICKABLE_SHAPE_BOX", 0}, {"CLICKABLE_SHAPE_CIRCLE", 1},
    };
    for (const K& k : consts) setConstant(L, k.n, k.v);
    auto flag = [&](const char* n, bool v) {
        lua_pushboolean(L, v);
        lua_setglobal(L, n);
    };
    flag("HOST_PLATFORM_IS_LINUX", true);
    flag("HOST_PLATFORM_IS_WINDOWS", false);
    flag("PLATFORM_IS_LINUX", true);
    flag("REED_FINAL", true);
}

}  // namespace oc::clover
