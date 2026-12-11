#include "WorldSave.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <random>
#include <stdexcept>
#include <system_error>

namespace fs = std::filesystem;

namespace saves {

namespace {

constexpr uint32_t kLevelMagic = 0x564c5457;  // "WTLV"
constexpr uint32_t kEditsMagic = 0x44455457;  // "WTED"
constexpr uint32_t kLevelFormat = 1;
constexpr uint32_t kEditsFormat = 1;
constexpr size_t kMaxNameLength = 64;

// Little-endian byte writer and bounds-checked reader.
class Writer {
public:
    void u8(uint8_t v) { bytes_.push_back(static_cast<char>(v)); }
    void u32(uint32_t v) {
        for (int i = 0; i < 4; ++i) u8(static_cast<uint8_t>(v >> (8 * i)));
    }
    void u64(uint64_t v) {
        for (int i = 0; i < 8; ++i) u8(static_cast<uint8_t>(v >> (8 * i)));
    }
    void i32(int32_t v) { u32(static_cast<uint32_t>(v)); }
    void i64(int64_t v) { u64(static_cast<uint64_t>(v)); }
    void f64(double v) {
        uint64_t bits;
        std::memcpy(&bits, &v, 8);
        u64(bits);
    }
    void vec(const glm::dvec3& v) { f64(v.x), f64(v.y), f64(v.z); }
    void str(const std::string& s) {
        u32(static_cast<uint32_t>(s.size()));
        bytes_.append(s);
    }
    const std::string& bytes() const { return bytes_; }

private:
    std::string bytes_;
};

class Reader {
public:
    explicit Reader(std::string bytes) : bytes_(std::move(bytes)) {}
    bool ok() const { return ok_; }
    bool atEnd() const { return pos_ == bytes_.size(); }
    uint8_t u8() {
        if (pos_ >= bytes_.size()) {
            ok_ = false;
            return 0;
        }
        return static_cast<uint8_t>(bytes_[pos_++]);
    }
    uint32_t u32() {
        uint32_t v = 0;
        for (int i = 0; i < 4; ++i) v |= static_cast<uint32_t>(u8()) << (8 * i);
        return v;
    }
    uint64_t u64() {
        uint64_t v = 0;
        for (int i = 0; i < 8; ++i) v |= static_cast<uint64_t>(u8()) << (8 * i);
        return v;
    }
    int32_t i32() { return static_cast<int32_t>(u32()); }
    int64_t i64() { return static_cast<int64_t>(u64()); }
    double f64() {
        const uint64_t bits = u64();
        double v;
        std::memcpy(&v, &bits, 8);
        return std::isfinite(v) ? v : (ok_ = false, 0.0);
    }
    glm::dvec3 vec() {
        const double x = f64(), y = f64(), z = f64();
        return {x, y, z};
    }
    std::string str(size_t maxLength) {
        const uint32_t n = u32();
        if (!ok_ || n > maxLength || bytes_.size() - pos_ < n) {
            ok_ = false;
            return {};
        }
        std::string s = bytes_.substr(pos_, n);
        pos_ += n;
        return s;
    }
    size_t remaining() const { return bytes_.size() - pos_; }

private:
    std::string bytes_;
    size_t pos_ = 0;
    bool ok_ = true;
};

bool readFile(const fs::path& path, std::string& out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return !in.bad();
}

// Writes path.tmp, keeps the current file as path_old, then renames the new one into place.
void writeFileAtomic(const fs::path& path, const std::string& bytes) {
    fs::path tmp = path;
    tmp += ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) throw std::runtime_error("cannot write " + tmp.string());
        out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        out.flush();
        if (!out) throw std::runtime_error("failed writing " + tmp.string());
    }
    std::error_code ec;
    if (fs::exists(path, ec)) {
        fs::path old = path;
        old += "_old";
        fs::rename(path, old, ec);  // best effort: a missing backup is no reason to fail the save
    }
    fs::rename(tmp, path, ec);
    if (ec) throw std::runtime_error("cannot replace " + path.string() + ": " + ec.message());
}

bool parseLevel(const std::string& bytes, const std::string& folder, LevelData& out, std::string& error) {
    Reader r(bytes);
    if (r.u32() != kLevelMagic) return error = "not a WorldThing level", false;
    const uint32_t format = r.u32();
    if (format != kLevelFormat) return error = "unknown level format " + std::to_string(format), false;
    LevelData d;
    d.info.folder = folder;
    d.info.generatorVersion = r.u32();
    d.info.seed = r.u32();
    d.info.mode = r.u8() == 1 ? GameMode::Survival : GameMode::Creative;
    d.info.name = r.str(kMaxNameLength);
    d.info.created = r.i64();
    d.info.lastPlayed = r.i64();
    d.time = r.f64();
    d.orbitAngle = r.f64();
    d.spinAngle = r.f64();
    d.moonAngle = r.f64();
    d.position = r.vec();
    d.velocity = r.vec();
    d.forward = r.vec();
    d.pitch = r.f64();
    d.flying = r.u8() != 0;
    d.cameraMode = std::clamp<int>(r.u8(), 0, 2);
    for (Block& b : d.hotbar) {
        const uint8_t v = r.u8();
        b = v < static_cast<uint8_t>(Block::Count) ? static_cast<Block>(v) : Block::Air;
    }
    d.selected = std::clamp<int>(r.u8(), 0, kHotbarSlots - 1);
    d.hotbarSet = r.u8() != 0;
    d.spawnDir = r.vec();
    if (!r.ok()) return error = "truncated or corrupt level.dat", false;
    if (glm::length(d.position) < 1.0) return error = "bad player position", false;
    out = std::move(d);
    return true;
}

}  // namespace

fs::path root() {
    if (const char* dir = std::getenv("WORLDTHING_SAVE_DIR"); dir && *dir) return dir;
#ifdef _WIN32
    if (const char* appData = std::getenv("APPDATA"); appData && *appData)
        return fs::u8path(appData) / "WorldThing" / "saves";
#endif
    if (const char* xdg = std::getenv("XDG_DATA_HOME"); xdg && *xdg) return fs::path(xdg) / "WorldThing" / "saves";
    if (const char* home = std::getenv("HOME"); home && *home)
        return fs::path(home) / ".local" / "share" / "WorldThing" / "saves";
    return fs::path("saves");
}

fs::path folderPath(const std::string& folder) { return root() / folder; }

bool readLevel(const std::string& folder, LevelData& out, std::string& error) {
    const fs::path dir = folderPath(folder);
    std::string bytes;
    if (readFile(dir / "level.dat", bytes) && parseLevel(bytes, folder, out, error)) return true;
    std::string oldError;
    if (readFile(dir / "level.dat_old", bytes) && parseLevel(bytes, folder, out, oldError)) {
        std::fprintf(stderr, "[saves] %s: level.dat unreadable (%s), using level.dat_old\n", folder.c_str(),
                     error.c_str());
        return true;
    }
    if (error.empty()) error = "no level.dat";
    return false;
}

bool readEdits(const std::string& folder, EditList& out, std::string& error) {
    out.clear();
    const fs::path dir = folderPath(folder);
    std::string bytes;
    if (!readFile(dir / "edits.dat", bytes)) {
        if (!fs::exists(dir / "edits.dat")) return true;  // a world nobody has built in yet
        return error = "cannot read edits.dat", false;
    }
    Reader r(std::move(bytes));
    if (r.u32() != kEditsMagic) return error = "not a WorldThing edits file", false;
    if (r.u32() != kEditsFormat) return error = "unknown edits format", false;
    const uint64_t columns = r.u64();
    if (columns > r.remaining() / 12) return error = "corrupt edits.dat", false;
    out.reserve(static_cast<size_t>(columns));
    for (uint64_t n = 0; n < columns && r.ok(); ++n) {
        const uint64_t key = r.u64();
        const uint32_t count = r.u32();
        if (count > r.remaining() / 5 || (key >> 40) >= 6) return error = "corrupt edits.dat", false;
        Terrain::ColumnEdits list;
        list.reserve(count);
        for (uint32_t e = 0; e < count; ++e) {
            const int32_t k = r.i32();
            const uint8_t b = r.u8();
            list.emplace_back(k, b < static_cast<uint8_t>(Block::Count) ? static_cast<Block>(b) : Block::Air);
        }
        out.emplace_back(key, std::move(list));
    }
    if (!r.ok()) return error = "truncated edits.dat", false;
    return true;
}

void writeLevel(const LevelData& d) {
    const fs::path dir = folderPath(d.info.folder);
    fs::create_directories(dir);
    Writer w;
    w.u32(kLevelMagic);
    w.u32(kLevelFormat);
    w.u32(d.info.generatorVersion);
    w.u32(d.info.seed);
    w.u8(static_cast<uint8_t>(d.info.mode));
    w.str(d.info.name.substr(0, kMaxNameLength));
    w.i64(d.info.created);
    w.i64(d.info.lastPlayed);
    w.f64(d.time);
    w.f64(d.orbitAngle);
    w.f64(d.spinAngle);
    w.f64(d.moonAngle);
    w.vec(d.position);
    w.vec(d.velocity);
    w.vec(d.forward);
    w.f64(d.pitch);
    w.u8(d.flying ? 1 : 0);
    w.u8(static_cast<uint8_t>(d.cameraMode));
    for (Block b : d.hotbar) w.u8(static_cast<uint8_t>(b));
    w.u8(static_cast<uint8_t>(d.selected));
    w.u8(d.hotbarSet ? 1 : 0);
    w.vec(d.spawnDir);
    writeFileAtomic(dir / "level.dat", w.bytes());
}

void writeEdits(const std::string& folder, const EditList& edits) {
    const fs::path dir = folderPath(folder);
    fs::create_directories(dir);
    Writer w;
    w.u32(kEditsMagic);
    w.u32(kEditsFormat);
    w.u64(edits.size());
    for (const auto& [key, list] : edits) {
        w.u64(key);
        w.u32(static_cast<uint32_t>(list.size()));
        for (const auto& [k, b] : list) {
            w.i32(k);
            w.u8(static_cast<uint8_t>(b));
        }
    }
    writeFileAtomic(dir / "edits.dat", w.bytes());
}

std::vector<WorldInfo> listWorlds() {
    std::vector<WorldInfo> out;
    std::error_code ec;
    for (const fs::directory_entry& e : fs::directory_iterator(root(), ec)) {
        if (!e.is_directory(ec)) continue;
        LevelData d;
        std::string error;
        const std::string folder = e.path().filename().string();
        if (readLevel(folder, d, error)) out.push_back(d.info);
        else std::fprintf(stderr, "[saves] skipping %s: %s\n", folder.c_str(), error.c_str());
    }
    std::sort(out.begin(), out.end(), [](const WorldInfo& a, const WorldInfo& b) {
        return a.lastPlayed != b.lastPlayed ? a.lastPlayed > b.lastPlayed : a.folder < b.folder;
    });
    return out;
}

std::string uniqueFolder(const std::string& name) {
    std::string base;
    for (char c : name) {
        const bool safe = std::isalnum(static_cast<unsigned char>(c)) || c == ' ' || c == '-' || c == '_' || c == '(' ||
                          c == ')' || c == '\'' || c == '!' || c == ',';
        base += safe ? c : '_';
    }
    while (!base.empty() && (base.back() == ' ' || base.back() == '.')) base.pop_back();
    while (!base.empty() && base.front() == ' ') base.erase(base.begin());
    if (base.empty()) base = "World";
    std::string folder = base;
    std::error_code ec;
    for (int n = 2; fs::exists(folderPath(folder), ec); ++n) folder = base + " (" + std::to_string(n) + ")";
    return folder;
}

bool renameWorld(const std::string& folder, const std::string& newName) {
    LevelData d;
    std::string error;
    if (!readLevel(folder, d, error)) return false;
    d.info.name = newName;
    try {
        writeLevel(d);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "[saves] rename failed: %s\n", e.what());
        return false;
    }
    return true;
}

bool deleteWorld(const std::string& folder) {
    if (folder.empty() || folder.find('/') != std::string::npos || folder == "." || folder == "..") return false;
    std::error_code ec;
    fs::remove_all(folderPath(folder), ec);
    return !ec;
}

uint32_t parseSeed(const std::string& text) {
    size_t a = 0, b = text.size();
    while (a < b && std::isspace(static_cast<unsigned char>(text[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(text[b - 1]))) --b;
    const std::string s = text.substr(a, b - a);
    if (s.empty()) return std::random_device{}();
    const bool negative = s[0] == '-';
    bool digits = s.size() > (negative ? 1u : 0u) && s.size() <= 20;
    for (size_t i = negative ? 1 : 0; i < s.size() && digits; ++i) digits = std::isdigit(static_cast<unsigned char>(s[i]));
    if (digits) {
        uint64_t v = 0;
        for (size_t i = negative ? 1 : 0; i < s.size(); ++i) v = v * 10 + static_cast<uint64_t>(s[i] - '0');
        return static_cast<uint32_t>(negative ? 0 - v : v);
    }
    uint32_t h = 2166136261u;  // FNV-1a
    for (char c : s) h = (h ^ static_cast<uint8_t>(c)) * 16777619u;
    return h;
}

}  // namespace saves
