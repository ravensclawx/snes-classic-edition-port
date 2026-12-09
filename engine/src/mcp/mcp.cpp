#include "mcp/mcp.h"

#include <algorithm>
#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <sstream>

namespace fs = std::filesystem;

namespace oc::mcp {

static std::string trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

// "[Section]" / "key=value" -> "Section.key" -> value
static std::map<std::string, std::string> readDesktop(const std::string& path) {
    std::map<std::string, std::string> out;
    std::ifstream f(path);
    std::string line, section;
    while (std::getline(f, line)) {
        line = trim(line);
        if (line.empty() || line[0] == '#') continue;
        if (line.front() == '[' && line.back() == ']') {
            section = line.substr(1, line.size() - 2);
            continue;
        }
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        out[section + "." + trim(line.substr(0, eq))] = trim(line.substr(eq + 1));
    }
    return out;
}

static int toInt(const std::string& s, int def = 0) {
    try {
        return std::stoi(s);
    } catch (...) {
        return def;
    }
}

std::vector<Title> scanGames(const Paths& p) {
    std::vector<Title> out;
    std::error_code ec;
    for (fs::directory_iterator it(p.gamesFolder(), ec), end; !ec && it != end; it.increment(ec)) {
        const fs::directory_entry& e = *it;
        if (std::error_code e2; !e.is_directory(e2)) continue;
        std::string code = e.path().filename().string();
        fs::path desktop = e.path() / (code + ".desktop");
        if (std::error_code e; !fs::exists(desktop, e)) continue;
        auto d = readDesktop(desktop.string());
        Title t;
        t.code = d.count("X-CLOVER Game.Code") ? d["X-CLOVER Game.Code"] : code;
        t.name = d["Desktop Entry.Name"];
        t.dir = e.path().string();
        t.rom = (e.path() / (code + ".sfrom")).string();
        t.players = toInt(d["X-CLOVER Game.Players"], 1);
        t.simultaneous = toInt(d["X-CLOVER Game.Simultaneous"], 0);
        t.saveCount = toInt(d["X-CLOVER Game.SaveCount"], 0);
        t.testId = toInt(d["X-CLOVER Game.TestID"], 0);
        t.testStatus = d["X-CLOVER Game.Status"];
        t.myplayDemoTime = toInt(d["X-CLOVER Game.MyPlayDemoTime"], 0);
        t.releaseDate = d.count("X-CLOVER Game.ReleaseDate") ? d["X-CLOVER Game.ReleaseDate"] : "1970/01/01";
        t.sortTitle = d["X-CLOVER Game.SortRawTitle"];
        t.sortPublisher = d.count("X-CLOVER Game.SortRawPublisher") ? d["X-CLOVER Game.SortRawPublisher"] : "Nintendo";
        t.copyright = d["X-CLOVER Game.Copyright"];
        std::string exec = d["Desktop Entry.Exec"];
        if (size_t o = exec.find("--volume "); o != std::string::npos) t.volume = toInt(exec.substr(o + 9), 100);
        if (std::error_code e; !fs::exists(t.rom, e) || code.find("PRODUCTION") != std::string::npos) continue;
        out.push_back(std::move(t));
    }
    std::sort(out.begin(), out.end(), [](const Title& a, const Title& b) { return a.code < b.code; });
    return out;
}

// .sfrom: a 0x30-byte header (u32 LE fields; [2] ROM offset, [3] end of ROM /
// start of canoe's PCM block), the cartridge ROM, then canoe's extras.
// The S-DSP's BRR decoder, one sample: s is the 4-bit nibble, p1/p2 the last
// two outputs (halved, as the DSP keeps them). Returns the sample as stored
// (doubled, 16 bits).
static int brrSample(int s, int range, int filter, int p1, int p2) {
    s = range <= 12 ? (s << range) >> 1 : (s >> 3) * 2048;
    switch (filter) {
    case 1: s += p1 + ((-p1) >> 4); break;
    case 2: s += p1 * 2 + ((-p1 * 3) >> 5) - p2 + (p2 >> 4); break;
    case 3: s += p1 * 2 + ((-p1 * 13) >> 6) - p2 + ((p2 * 3) >> 4); break;
    }
    s = std::clamp(s, -32768, 32767);
    return (int16_t)(s * 2);
}

// Encodes 16 samples (as the DSP stores them) into a 9-byte BRR block that
// decodes back to them, given the two samples before. flags: loop/end bits.
static long brrEncode(const int16_t* pcm, int h1, int h2, uint8_t flags, uint8_t* out) {
    long best = -1;
    for (int filter = 0; filter < 4 && best != 0; ++filter) {
        for (int range = 0; range <= 12 && best != 0; ++range) {
            int p1 = h1 >> 1, p2 = h2 >> 1;
            long err = 0;
            uint8_t blk[9] = {(uint8_t)(range << 4 | filter << 2 | (flags & 3))};
            for (int i = 0; i < 16; ++i) {
                int bn = 0, bv = 0, be = INT32_MAX;
                for (int n = -8; n < 8; ++n) {
                    int v = brrSample(n, range, filter, p1, p2), e = std::abs(v - pcm[i]);
                    if (e < be) be = e, bn = n, bv = v;
                }
                err += be;
                blk[1 + i / 2] |= (uint8_t)((bn & 15) << (i & 1 ? 0 : 4));
                p2 = p1, p1 = bv >> 1;
            }
            if (best < 0 || err < best) {
                best = err;
                std::memcpy(out, blk, 9);
            }
        }
    }
    return best;
}

// The SNES Classic's ROMs have their sound samples taken out: each 9-byte BRR
// block is "PCMF", a 24-bit sample index into the .sfrom's PCM section (the
// block decoded, big-endian 16-bit) and the block's flags, for canoe to read
// as PCM. Any other emulator hears near silence, so put the BRR back.
static int restoreBrr(std::string& rom, const std::string& pcmData) {
    const size_t nPcm = pcmData.size() / 2;
    std::vector<int16_t> pcm(nPcm);
    for (size_t i = 0; i < nPcm; ++i)
        pcm[i] = (int16_t)((uint8_t)pcmData[i * 2] << 8 | (uint8_t)pcmData[i * 2 + 1]);
    int n = 0, inexact = 0;
    for (size_t o = 0; o + 9 <= rom.size(); ++o) {
        if (rom.compare(o, 4, "PCMF") != 0) continue;
        size_t idx = (uint8_t)rom[o + 4] | (uint8_t)rom[o + 5] << 8 | (size_t)(uint8_t)rom[o + 6] << 16;
        if (idx + 16 > nPcm) continue;
        int h1 = idx >= 1 ? pcm[idx - 1] : 0, h2 = idx >= 2 ? pcm[idx - 2] : 0;
        uint8_t flags = (uint8_t)rom[o + 7], blk[9];
        long err = brrEncode(&pcm[idx], h1, h2, flags, blk);
        // At a sample's start the samples before belong to another one.
        if (err) {
            uint8_t alt[9];
            long e0 = brrEncode(&pcm[idx], 0, 0, flags, alt);
            if (e0 < err) err = e0, std::memcpy(blk, alt, 9);
        }
        std::memcpy(&rom[o], blk, 9);
        if (err) ++inexact;
        ++n;
        o += 8;
    }
    if (inexact) std::printf("[mcp] %d of %d sound blocks approximate\n", inexact, n);
    return n;
}

std::string extractRom(const Paths& p, const Title& t) {
    std::error_code ec;
    fs::create_directories(p.romCache(), ec);
    std::string out = p.romCache() + "/" + t.code + ".brr.sfc";  // .brr: samples put back
    if (fs::exists(out, ec) && fs::file_size(out, ec) > 0 &&
        fs::last_write_time(out, ec) >= fs::last_write_time(t.rom, ec))
        return out;
    fs::remove(p.romCache() + "/" + t.code + ".sfc", ec);
    std::ifstream in(t.rom, std::ios::binary);
    std::string d((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    auto u32 = [&](size_t o) {
        return o + 4 <= d.size() ? (uint32_t)(uint8_t)d[o] | (uint32_t)(uint8_t)d[o + 1] << 8 |
                                       (uint32_t)(uint8_t)d[o + 2] << 16 | (uint32_t)(uint8_t)d[o + 3] << 24
                                 : 0u;
    };
    uint32_t start = u32(8), end = u32(12), pcmEnd = u32(16);
    if (d.size() < 0x30 || u32(0) != 0x100 || start < 0x30 || end <= start || end > d.size()) {
        std::fprintf(stderr, "[mcp] %s: not an sfrom\n", t.rom.c_str());
        return "";
    }
    std::string rom = d.substr(start, end - start);
    if (pcmEnd > end && pcmEnd <= d.size()) {
        int n = restoreBrr(rom, d.substr(end, pcmEnd - end));
        std::printf("[mcp] %s: %d sound sample blocks put back\n", t.code.c_str(), n);
    }
    std::ofstream o(out, std::ios::binary);
    o.write(rom.data(), (std::streamsize)rom.size());
    return o ? out : "";
}

// Lua single-quoted string literal.
static std::string q(const std::string& s) {
    std::string o = "'";
    for (char c : s) {
        if (c == '\\' || c == '\'') o += '\\';
        if (c == '\n') {
            o += "\\n";
            continue;
        }
        o += c;
    }
    return o + "'";
}

static std::vector<std::string> listFiles(const fs::path& dir, const std::string& ext) {
    std::vector<std::string> v;
    std::error_code ec;
    // Non-throwing forms throughout: Horizon's stat can fail in odd ways.
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code e2;
        if (it->is_regular_file(e2) && it->path().extension() == ext) v.push_back(it->path().string());
    }
    std::sort(v.begin(), v.end());
    return v;
}

bool writeMenuLua(const Paths& p, const std::vector<Title>& titles, const MenuState& st) {
    std::error_code ec;
    fs::create_directories(p.persistent(), ec);
    fs::create_directories(p.volatileDir(), ec);
    std::ostringstream o;
    o << "titles_list = {\n";
    for (const Title& t : titles) {
        fs::path dir = t.dir;
        o << "  [" << q(t.code) << "] = {\n";
        o << "    game_code=" << q(t.code) << ", title=" << q("MSG_" + t.code) << ", players=" << t.players
          << ", simultaneous=" << t.simultaneous << ", myplay_demo_time=" << t.myplayDemoTime
          << ", test_id=" << t.testId << ", test_status=" << q(t.testStatus) << ",\n";
        o << "    release_date=" << q(t.releaseDate) << ", save_count=" << t.saveCount << ", raw_title=" << q(t.name)
          << ", sort_raw_title=" << q(t.sortTitle) << ", sort_raw_publisher=" << q(t.sortPublisher) << ",\n";
        o << "    copyright=" << q(t.copyright) << ",\n";
        o << "    thumbnail=" << q((dir / (t.code + ".png")).string()) << ",\n";
        o << "    pixel_images={";
        for (auto& f : listFiles(dir / "pixelart", ".png")) o << q(f) << ",";
        o << "},\n    autoplay={";
        for (auto& f : listFiles(dir / "autoplay", ".inputs")) o << q(f) << ",";
        o << "},\n    superplay={";
        for (auto& f : listFiles(dir / "superplay", ".inputs")) o << q(f) << ",";
        o << "},\n  },\n";
    }
    o << "}\n";
    long shutdown = 0;
    if (std::ifstream sf(p.shutdownFile()); sf) sf >> shutdown;
    o << "MCP_SHARED_FILE = " << q(p.commandFile()) << "\n";
    o << "LANGUAGE_FILE = " << q(p.languageFile()) << "\n";
    o << "FOCUS_TITLE = " << q(st.focusTitle) << "\n";
    o << "TITLE_RETURN_CODE=" << st.returnCode << "\n";
    o << "LAST_SHUTDOWN_REASON=" << q(st.lastShutdownReason) << "\n";
    o << "AUTO_SHUTDOWN_TIMER=" << shutdown << "\n";
    o << "PREVIOUS_COMMAND=" << q(st.previousCommand) << "\n";
    o << "WAIT_TRANSITION_FD=-1\nSTART_TRANSITION_FD=-1\nFINISH_TRANSITION_FD=-1\n";
    {
        std::ofstream f(p.menuLua());
        f << o.str();
        if (!f) return false;
    }
    // What the console's clover-ui wrapper script writes (menu.vars.lua).
    std::ostringstream v;
    v << "VERSION_PATH = { " << q(p.rootfs + "/etc/issue") << ", ";
    for (auto& f : listFiles(p.rootfs + "/etc/clover/version", "")) v << q(f) << ", ";
    v << "}\n";
    v << "VOLATILE_SUSPENSION_POINTS_PATH=" << q(p.volatileDir()) << "\n";
    v << "PERSISTENT_SUSPENSION_POINTS_PATH=" << q(p.persistent()) << "\n";
    if (fs::is_directory(p.backgrounds(), ec)) v << "DECORATIVE_FRAMES_PATH=" << q(p.backgrounds()) << "\n";
    std::ofstream f(p.varsLua());
    f << v.str();
    return (bool)f;
}

Command readCommand(const Paths& p) {
    Command c;
    std::ifstream f(p.commandFile());
    if (!f) return c;
    std::map<std::string, std::string> kv;
    for (std::string l; std::getline(f, l);) {
        size_t eq = l.find('=');
        if (eq != std::string::npos) kv[trim(l.substr(0, eq))] = trim(l.substr(eq + 1));
    }
    f.close();
    std::error_code ec;
    fs::remove(p.commandFile(), ec);
    auto at = [&](const char* k) { return kv.count(k) ? kv[k] : std::string(); };
    c.type = at("command");
    c.code = at("title_id");
    if (!at("display_mode").empty()) c.displayMode = at("display_mode");
    c.stateIn = at("load_suspendpoint_filename");
    c.stateOut = at("save_suspendpoint_filename");
    c.rollbackMode = at("rollback_mode");
    c.rollbackIn = at("load_rollbackdata_path");
    c.rollbackOut = at("save_rollbackdata_path");
    c.timeIn = at("load_time_filename");
    c.timeOut = at("save_time_filename");
    c.screenshot = at("screenshot_filename");
    c.decorative = at("decorative_filename");
    c.inputs = at("keyinput_filename");
    c.sram = at("sram_filename");
    c.rawOptions = at("raw_options");
    return c;
}

static void parseLocale(const std::string& s, std::string& language, int& region) {
    size_t us = s.find('_');
    if (us == std::string::npos) return;
    language = s.substr(0, us);
    std::string r = s.substr(us + 1);
    region = r == "EUR" ? 2 : r == "JPN" ? 4 : 1;
}

void readLanguage(const Paths& p, std::string& language, int& region) {
    std::ifstream f(p.languageFile());
    std::string s;
    if (f >> s) parseLocale(s, language, region);
}

void readDefaultLanguage(const Paths& p, std::string& language, int& region) {
    std::ifstream f(p.rootfs + "/etc/clover/LANGUAGE");
    std::string s;
    if (f >> s) parseLocale(s, language, region);
}

}  // namespace oc::mcp
