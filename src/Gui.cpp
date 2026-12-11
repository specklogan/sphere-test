#include "Gui.h"

#include "Weather.h"
#include "WorldSave.h"

#include <GLFW/glfw3.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <ctime>
#include <iterator>
#include <random>

namespace {

using Color = UiBuilder::Color;

const Color kTextWhite{224, 224, 224, 255};
const Color kTextHover{255, 255, 160, 255};
const Color kTextDisabled{160, 160, 160, 255};
const Color kTextYellow{255, 255, 85, 255};
const Color kTextTitle{255, 255, 255, 255};
const Color kTextGrey{160, 160, 160, 255};
const Color kTextDark{128, 128, 128, 255};
const Color kTextRed{255, 85, 85, 255};

// Item selection: nine columns of 18 x 18 slots, a scroll bar beside them and the hotbar row underneath.
constexpr int kCols = 9;
constexpr int kRows = 8;  // visible rows
constexpr float kSlot = 18.0f;
constexpr float kGridX = 7.0f, kGridY = 18.0f;
constexpr float kBarX = kGridX + kCols * kSlot + 4.0f, kBarW = 12.0f;
constexpr float kHotbarY = kGridY + kRows * kSlot + 6.0f;
constexpr float kPanelW = kBarX + kBarW + 7.0f;
constexpr float kPanelH = kHotbarY + kSlot + 7.0f;

// World list: rows of a 32 x 32 icon and three lines of text.
constexpr float kListW = 220.0f;
constexpr float kListRowH = 36.0f;
constexpr float kListTop = 28.0f;

constexpr double kDoubleClickSeconds = 0.35;

const char* const kSplashes[] = {
    "Now on a sphere!",     "Round all the way down!", "70% ocean!",     "Also try orbit!",
    "Mind the meteors!",    "Cube-sphere certified!",  "Rivers included!", "Now with weather!",
    "42,000 blocks of radius!", "Watch the moon phases!",
};

void centeredText(UiBuilder& b, float cx, float y, const std::string& s, Color color) {
    b.text(std::floor(cx - UiBuilder::textWidth(s) * 0.5f), y, s, color);
}

bool inside(glm::vec2 c, float x, float y, float w, float h) { return c.x >= x && c.y >= y && c.x < x + w && c.y < y + h; }

// Text cut to fit maxWidth GUI pixels, with "..." when shortened.
std::string fitText(std::string s, float maxWidth) {
    if (UiBuilder::textWidth(s) <= maxWidth) return s;
    while (!s.empty() && UiBuilder::textWidth(s + "...") > maxWidth) s.pop_back();
    return s + "...";
}

std::string trimmed(const std::string& s) {
    const size_t a = s.find_first_not_of(' ');
    if (a == std::string::npos) return {};
    return s.substr(a, s.find_last_not_of(' ') - a + 1);
}

std::string formatDate(int64_t seconds) {
    if (seconds <= 0) return "never";
    const std::time_t t = static_cast<std::time_t>(seconds);
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    char buf[32];
    std::strftime(buf, sizeof(buf), "%m/%d/%y %H:%M", &tm);
    return buf;
}

// Create World and Edit World lay out for a 240-high screen and move down a little on taller ones.
float formTop(float virtualH) { return std::floor(std::max(0.0f, (virtualH - 240.0f) / 4.0f)); }

}  // namespace

Gui::Gui() {
    std::random_device rd;
    splash_ = kSplashes[rd() % std::size(kSplashes)];
}

const std::vector<Block>& Gui::items() {
    static const std::vector<Block> list = [] {
        using B = Block;
        std::vector<Block> v = {
            // Rock
            B::Stone, B::Granite, B::Diorite, B::Marble, B::Basalt, B::Gabbro, B::Slate, B::Shale, B::Limestone,
            B::Sandstone, B::Conglomerate, B::CoalOre, B::IronOre, B::CopperOre, B::TinOre, B::Planks, B::Torch, B::Cactus,
            // Trees
            B::OakLog, B::BirchLog, B::SpruceLog, B::JungleLog, B::AcaciaLog,
            B::OakLeaves, B::BirchLeaves, B::SpruceLeaves, B::JungleLeaves, B::AcaciaLeaves,
            // Ground
            B::Grass, B::Dirt, B::CoarseDirt, B::Podzol, B::Mud, B::Clay, B::Gravel, B::Sand, B::RedSand,
            B::Snow, B::SnowyGrass, B::Ice, B::PackedIce,
            B::Terracotta, B::TerracottaWhite, B::TerracottaYellow, B::TerracottaOrange, B::TerracottaRed,
            B::TerracottaBrown,
            // Liquids
            B::Water, B::Lava,
            // Plants (two-block plants by their lower half: placing one places both)
            B::ShortGrass, B::Fern, B::TallGrassLower, B::DryGrass, B::Bush, B::DeadBush, B::RedFlower,
            B::YellowFlower, B::BlueFlower, B::WhiteFlower, B::PurpleFlower, B::SunflowerLower, B::ReedsLower,
            B::Seagrass, B::Kelp,
        };
        // Anything added to the Block enum later still shows up, at the end.
        for (int i = 1; i < static_cast<int>(Block::Count); ++i) {
            const auto b = static_cast<Block>(i);
            if (isTallPlantUpper(b) || b == Block::KelpTop) continue;
            if (std::find(v.begin(), v.end(), b) == v.end()) v.push_back(b);
        }
        return v;
    }();
    return list;
}

void Gui::open(Screen s) {
    sliderDrag_ = -1;
    if ((s == Screen::Options || s == Screen::Controls) && (screen_ == Screen::Pause || screen_ == Screen::Title))
        optionsParent_ = screen_;
    const Screen previous = screen_;
    screen_ = s;
    if (s == Screen::Inventory) scrollRow_ = std::min(scrollRow_, maxScroll());
    if (s == Screen::Title) message_.clear();
    if (s == Screen::WorldList && previous != Screen::WorldList) refreshWorlds();
    if (s == Screen::CreateWorld) {
        fields_[0] = {};
        fields_[0].text = "New World";
        fields_[0].caret = fields_[0].text.size();
        fields_[1] = {};
        focused_ = 0;
        createMode_ = GameMode::Creative;
    }
    if (s == Screen::EditWorld) {
        fields_[0] = {};
        if (const WorldInfo* w = selected()) fields_[0].text = w->name;
        fields_[0].caret = fields_[0].text.size();
        focused_ = 0;
    }
    layoutFields();
}

void Gui::setLoading(std::string title, std::string detail, float progress) {
    loadingTitle_ = std::move(title);
    loadingDetail_ = std::move(detail);
    loadingProgress_ = progress;
}

void Gui::refreshWorlds() {
    const std::string keep = selected() ? selected()->folder : std::string();
    worlds_ = saves::listWorlds();
    selectedWorld_ = -1;
    if (!keep.empty()) selectWorld(keep);
    listScroll_ = std::clamp(listScroll_, 0, maxListScroll());
}

void Gui::selectWorld(const std::string& folder) {
    for (size_t n = 0; n < worlds_.size(); ++n)
        if (worlds_[n].folder == folder) selectedWorld_ = static_cast<int>(n);
    scrollToSelection();
}

const WorldInfo* Gui::selected() const {
    return selectedWorld_ >= 0 && selectedWorld_ < static_cast<int>(worlds_.size()) ? &worlds_[selectedWorld_] : nullptr;
}

glm::vec2 Gui::cursorGui() const {
    return {static_cast<float>(cursorX_) / static_cast<float>(scale_), static_cast<float>(cursorY_) / static_cast<float>(scale_)};
}

Gui::ListLayout Gui::listLayout() const {
    const float x = std::floor(virtualW_ * 0.5f - kListW * 0.5f);
    const int rows = std::max(1, static_cast<int>((virtualH_ - 64.0f - kListTop) / kListRowH));
    return {x, kListTop, kListW, kListRowH, rows};
}

int Gui::hoveredWorld() const {
    const ListLayout l = listLayout();
    const glm::vec2 c = cursorGui();
    if (!inside(c, l.x - 2, l.y - 2, l.w + 4, l.rows * l.rowH)) return -1;
    const int index = listScroll_ + static_cast<int>((c.y - (l.y - 2)) / l.rowH);
    return index < static_cast<int>(worlds_.size()) ? index : -1;
}

int Gui::maxListScroll() const { return std::max(0, static_cast<int>(worlds_.size()) - listLayout().rows); }

void Gui::scrollToSelection() {
    if (selectedWorld_ < 0) return;
    const int rows = listLayout().rows;
    if (selectedWorld_ < listScroll_) listScroll_ = selectedWorld_;
    if (selectedWorld_ >= listScroll_ + rows) listScroll_ = selectedWorld_ - rows + 1;
    listScroll_ = std::clamp(listScroll_, 0, maxListScroll());
}

int Gui::fieldCount() const {
    return screen_ == Screen::CreateWorld ? 2 : screen_ == Screen::EditWorld ? 1 : 0;
}

void Gui::layoutFields() {
    const float cx = std::floor(virtualW_ * 0.5f), top = formTop(virtualH_);
    for (TextField& f : fields_) f.x = cx - 100, f.w = 200, f.h = 20;
    if (screen_ == Screen::CreateWorld) {
        fields_[0].y = 43 + top;
        fields_[1].y = 139 + top;
    } else if (screen_ == Screen::EditWorld) {
        fields_[0].y = 51 + top;
    }
}

std::vector<Gui::Button> Gui::buttons() const {
    std::vector<Button> out;
    const float cx = std::floor(virtualW_ * 0.5f);
    switch (screen_) {
        case Screen::Pause: {
            const float top = std::floor(virtualH_ / 4.0f) + 8.0f;
            out.push_back({cx - 100, top, 200, 20, "Back to Game", true, kBack});
            out.push_back({cx - 100, top + 24, 98, 20, "Options...", true, kOptions});
            out.push_back({cx + 2, top + 24, 98, 20, "Controls...", true, kControls});
            out.push_back({cx - 100, top + 48, 200, 20, worldSaved_ ? "Save and Quit to Title" : "Quit to Title", true,
                           kQuitToTitle});
            break;
        }
        case Screen::Options:
        case Screen::Controls: {
            // Placeholders, disabled while settings are under construction, except FOV, Video Settings and Display.
            static constexpr std::array<const char*, 6> kOptionsLabels = {
                "FOV", "Video Settings...", "Display", "Sound...", "Mouse Sensitivity", "Language..."};
            // What the default bindings are (Gameplay.cs), shown but not yet rebindable.
            static constexpr std::array<const char*, 10> kControlsLabels = {
                "Forward: W", "Back: S", "Left: A", "Right: D", "Jump / Up: Space", "Down: Left Ctrl",
                "Sprint: Left Shift", "Items: E", "Fly: F", "Camera: V"};
            const bool options = screen_ == Screen::Options;
            const char* const* labels = options ? kOptionsLabels.data() : kControlsLabels.data();
            const int n = options ? static_cast<int>(kOptionsLabels.size()) : static_cast<int>(kControlsLabels.size());
            const float top = std::floor(virtualH_ / 6.0f) + 12.0f;
            for (int i = 0; i < n; ++i)
                out.push_back({cx - 155 + (i % 2) * 160, top + (i / 2) * 24, 150, 20, labels[i], false, kDisabled});
            if (options) {
                out[0] = {out[0].x, out[0].y, 150, 20, sliderLabel(kFov, sliderShown(kFov)), true, kFov};
                out[1].enabled = true;
                out[1].id = kVideoSettings;
                Button& display = out[2];
                display.label = std::string("Display: ") + displayModeName(displayMode_);
                display.enabled = true;
                display.id = kDisplayMode;
                out.push_back({cx - 155, top + 3 * 24, 150, 20, sliderLabel(kGuiScale, sliderShown(kGuiScale)), true,
                               kGuiScale});
            }
            const int rows = options ? (n + 2) / 2 : (n + 1) / 2;  // options: plus the GUI Scale row
            out.push_back({cx - 100, std::min(top + rows * 24 + 12, virtualH_ - 28), 200, 20, "Done", true, kDone});
            break;
        }
        case Screen::VideoSettings: {
            static const char* const kShadowNames[] = {"Off", "Low", "Medium", "High"};
            static const char* const kCloudNames[] = {"Off", "Fast", "Fancy"};
            static const char* const kWaterNames[] = {"Low", "Medium", "High"};
            const VideoSettings& v = video_;
            auto onOff = [](bool b) { return std::string(b ? "On" : "Off"); };
            const std::vector<std::pair<std::string, int>> controls = {
                {std::string("Graphics: ") + graphicsPresetName(presetOf(v)), kPreset},
                {sliderLabel(kRenderDistance, sliderShown(kRenderDistance)), kRenderDistance},
                {std::string("Shadows: ") + kShadowNames[std::clamp(v.shadows, 0, 3)], kShadows},
                {sliderLabel(kShadowDistance, sliderShown(kShadowDistance)), kShadowDistance},
                {std::string("Clouds: ") + kCloudNames[std::clamp(v.clouds, 0, 2)], kClouds},
                {std::string("Anti-aliasing: ") + antiAliasingName(v.antiAliasing), kAntiAliasing},
                {"Bloom: " + onOff(v.bloom), kBloom},
                {std::string("Rain/Snow: ") + (v.particles == 0 ? "Fewer" : "All"), kParticles},
                {std::string("Water: ") + kWaterNames[std::clamp(v.water, 0, 2)], kWater},
                {"VSync: " + onOff(v.vsync), kVsync},
                {std::string("Weather: ") + Weather::overrideName(static_cast<Weather::Override>(weather_)), kWeather},
            };
            const float top = std::floor(virtualH_ / 6.0f) + 12.0f;
            const int n = static_cast<int>(controls.size());
            for (int i = 0; i < n; ++i)
                out.push_back({cx - 155 + (i % 2) * 160, top + (i / 2) * 24, 150, 20, controls[i].first,
                               !(controls[i].second == kShadowDistance && v.shadows == 0), controls[i].second});
            out.push_back({cx - 100, std::min(top + ((n + 1) / 2) * 24 + 12, virtualH_ - 28), 200, 20, "Done", true,
                           kVideoDone});
            break;
        }
        case Screen::Title: {
            const float top = std::floor(virtualH_ / 4.0f) + 48.0f;
            out.push_back({cx - 100, top, 200, 20, "Singleplayer", true, kSingleplayer});
            out.push_back({cx - 100, top + 24, 200, 20, "Multiplayer", false, kDisabled});
            out.push_back({cx - 100, top + 60, 98, 20, "Options...", true, kOptions});
            out.push_back({cx + 2, top + 60, 98, 20, "Quit Game", true, kQuitGame});
            break;
        }
        case Screen::WorldList: {
            const bool sel = selected() != nullptr;
            const float y1 = virtualH_ - 52, y2 = virtualH_ - 28;
            out.push_back({cx - 154, y1, 150, 20, "Play Selected World", sel, kPlaySelected});
            out.push_back({cx + 4, y1, 150, 20, "Create New World", true, kCreateNew});
            out.push_back({cx - 154, y2, 72, 20, "Edit", sel, kEdit});
            out.push_back({cx - 76, y2, 72, 20, "Delete", sel, kDelete});
            out.push_back({cx + 4, y2, 150, 20, "Cancel", true, kCancel});
            break;
        }
        case Screen::CreateWorld: {
            const float top = formTop(virtualH_);
            const bool creative = createMode_ == GameMode::Creative;
            out.push_back({cx - 100, 80 + top, 200, 20, creative ? "Game Mode: Creative" : "Game Mode: Survival", true,
                           kGameMode});
            out.push_back({cx - 154, virtualH_ - 28, 150, 20, "Create New World", creative, kCreate});
            out.push_back({cx + 4, virtualH_ - 28, 150, 20, "Cancel", true, kCancel});
            break;
        }
        case Screen::EditWorld:
            out.push_back({cx - 154, virtualH_ - 28, 150, 20, "Save", true, kSaveEdit});
            out.push_back({cx + 4, virtualH_ - 28, 150, 20, "Cancel", true, kCancel});
            break;
        case Screen::DeleteWorld: {
            const float y = std::floor(virtualH_ * 0.5f) + 16;
            out.push_back({cx - 154, y, 150, 20, "Delete", true, kConfirmDelete});
            out.push_back({cx + 4, y, 150, 20, "Cancel", true, kCancel});
            break;
        }
        default: break;
    }
    return out;
}

void Gui::inventoryLayout(float& x, float& y) const {
    x = std::floor((virtualW_ - kPanelW) * 0.5f);
    y = std::floor((virtualH_ - kPanelH) * 0.5f);
}

int Gui::maxScroll() const {
    const int rows = (static_cast<int>(items().size()) + kCols - 1) / kCols;
    return std::max(0, rows - kRows);
}

int Gui::hoveredItem() const {
    float px, py;
    inventoryLayout(px, py);
    const glm::vec2 c = cursorGui() - glm::vec2(px + kGridX, py + kGridY);
    if (c.x < 0 || c.y < 0 || c.x >= kCols * kSlot || c.y >= kRows * kSlot) return -1;
    const int index = (static_cast<int>(c.y / kSlot) + scrollRow_) * kCols + static_cast<int>(c.x / kSlot);
    return index < static_cast<int>(items().size()) ? index : -1;
}

int Gui::hoveredHotbarSlot() const {
    float px, py;
    inventoryLayout(px, py);
    const glm::vec2 c = cursorGui() - glm::vec2(px + kGridX, py + kHotbarY);
    if (c.x < 0 || c.y < 0 || c.x >= kHotbarSlots * kSlot || c.y >= kSlot) return -1;
    return static_cast<int>(c.x / kSlot);
}

void Gui::click(int id, std::vector<Action>& out) {
    switch (id) {
        case kBack: out.push_back({Action::Kind::Resume}); break;
        case kOptions: open(Screen::Options); break;
        case kControls: open(Screen::Controls); break;
        case kQuitToTitle: out.push_back({Action::Kind::QuitToTitle}); break;
        case kDone: open(optionsParent_); break;
        case kDisplayMode: {  // cycles Windowed -> Borderless -> Fullscreen
            const DisplayMode next = displayMode_ == DisplayMode::Windowed     ? DisplayMode::Borderless
                                     : displayMode_ == DisplayMode::Borderless ? DisplayMode::Fullscreen
                                                                               : DisplayMode::Windowed;
            out.push_back({Action::Kind::SetDisplayMode, Block::Air, static_cast<int>(next)});
            break;
        }
        case kVideoSettings: open(Screen::VideoSettings); break;
        case kVideoDone: open(Screen::Options); break;
        case kPreset: {  // Low -> Medium -> High -> Ultra -> Low (Custom goes to Low)
            const GraphicsPreset p = presetOf(video_);
            const GraphicsPreset next = p == GraphicsPreset::Low      ? GraphicsPreset::Medium
                                        : p == GraphicsPreset::Medium ? GraphicsPreset::High
                                        : p == GraphicsPreset::High   ? GraphicsPreset::Ultra
                                                                      : GraphicsPreset::Low;
            emitVideo(applyPreset(video_, next), out);
            break;
        }
        case kShadows: {
            VideoSettings v = video_;
            v.shadows = (v.shadows + 1) % 4;
            emitVideo(v, out);
            break;
        }
        case kClouds: {
            VideoSettings v = video_;
            v.clouds = (v.clouds + 1) % 3;
            emitVideo(v, out);
            break;
        }
        case kAntiAliasing: {
            VideoSettings v = video_;
            v.antiAliasing = static_cast<AntiAliasing>((static_cast<int>(v.antiAliasing) + 1) % 4);
            emitVideo(v, out);
            break;
        }
        case kBloom: {
            VideoSettings v = video_;
            v.bloom = !v.bloom;
            emitVideo(v, out);
            break;
        }
        case kWeather: {
            weather_ = (weather_ + 1) % static_cast<int>(Weather::Override::Count);
            out.push_back({Action::Kind::SetWeather, Block::Air, weather_});
            break;
        }
        case kParticles: {
            VideoSettings v = video_;
            v.particles = v.particles == 0 ? 1 : 0;
            emitVideo(v, out);
            break;
        }
        case kWater: {
            VideoSettings v = video_;
            v.water = (v.water + 1) % 3;
            emitVideo(v, out);
            break;
        }
        case kVsync: {
            VideoSettings v = video_;
            v.vsync = !v.vsync;
            emitVideo(v, out);
            break;
        }
        case kSingleplayer: open(Screen::WorldList); break;
        case kQuitGame: out.push_back({Action::Kind::Quit}); break;
        case kPlaySelected:
            if (const WorldInfo* w = selected()) {
                Action a{Action::Kind::PlayWorld};
                a.folder = w->folder;
                out.push_back(std::move(a));
            }
            break;
        case kCreateNew: open(Screen::CreateWorld); break;
        case kEdit:
            if (selected()) open(Screen::EditWorld);
            break;
        case kDelete:
            if (selected()) open(Screen::DeleteWorld);
            break;
        case kCancel: open(screen_ == Screen::WorldList ? Screen::Title : Screen::WorldList); break;
        case kGameMode:
            createMode_ = createMode_ == GameMode::Creative ? GameMode::Survival : GameMode::Creative;
            break;
        case kCreate:
            if (createMode_ == GameMode::Creative) {  // Survival is not playable yet
                Action a{Action::Kind::CreateWorld};
                a.name = trimmed(fields_[0].text);
                if (a.name.empty()) a.name = "New World";
                a.seedText = fields_[1].text;
                a.mode = createMode_;
                out.push_back(std::move(a));
            }
            break;
        case kSaveEdit:
            if (const WorldInfo* w = selected()) {
                std::string name = trimmed(fields_[0].text);
                if (name.empty()) name = "New World";
                if (!saves::renameWorld(w->folder, name)) message_ = "Could not rename '" + w->name + "'";
            }
            open(Screen::WorldList);
            break;
        case kConfirmDelete:
            if (const WorldInfo* w = selected()) {
                if (!saves::deleteWorld(w->folder)) message_ = "Could not delete '" + w->name + "'";
                selectedWorld_ = -1;
            }
            open(Screen::WorldList);
            break;
        default: break;
    }
}

void Gui::submit(std::vector<Action>& out) {
    switch (screen_) {
        case Screen::WorldList: click(kPlaySelected, out); break;
        case Screen::CreateWorld: click(kCreate, out); break;
        case Screen::EditWorld: click(kSaveEdit, out); break;
        case Screen::DeleteWorld: click(kConfirmDelete, out); break;
        default: break;
    }
}

void Gui::mouseButton(int button, int action, const HotbarState& hotbar, std::vector<Action>& out) {
    if (sliderDrag_ >= 0 && button == GLFW_MOUSE_BUTTON_LEFT && action == GLFW_RELEASE) {
        const int id = sliderDrag_;
        sliderDrag_ = -1;
        commitSlider(id, sliderValue_, out);
        return;
    }
    if (action != GLFW_PRESS) return;
    if (button == GLFW_MOUSE_BUTTON_LEFT && (screen_ == Screen::Options || screen_ == Screen::VideoSettings)) {
        for (const Button& s : buttons()) {
            if (!isSlider(s.id) || !s.enabled || !inside(cursorGui(), s.x, s.y, s.w, s.h)) continue;
            sliderDrag_ = s.id;
            sliderValue_ = sliderValueAt(s, cursorGui().x);
            if (s.id != kGuiScale) commitSlider(s.id, sliderValue_, out);
            return;
        }
    }
    if (screen_ == Screen::Inventory) {
        if (button != GLFW_MOUSE_BUTTON_LEFT) return;
        // An item goes into the selected hotbar slot; a hotbar slot is selected (a classic creative picker).
        if (const int item = hoveredItem(); item >= 0) {
            out.push_back({Action::Kind::SetHotbar, items()[item], hotbar.selected});
        } else if (const int slot = hoveredHotbarSlot(); slot >= 0) {
            out.push_back({Action::Kind::SetHotbar, Block::Air, slot});
        }
        return;
    }
    if (button != GLFW_MOUSE_BUTTON_LEFT) return;
    const glm::vec2 c = cursorGui();

    // A text field: focus it, with the caret at the character clicked.
    for (int i = 0; i < fieldCount(); ++i) {
        TextField& f = fields_[i];
        if (!inside(c, f.x, f.y, f.w, f.h)) continue;
        focused_ = i;
        const float rel = c.x - (f.x + 4);
        float x = 0.0f;
        f.caret = 0;
        for (size_t n = 0; n < f.text.size(); ++n) {
            const float w = UiBuilder::textWidth(std::string_view(&f.text[n], 1));
            if (x + w * 0.5f > rel) break;
            x += w;
            f.caret = n + 1;
        }
        return;
    }

    // A world in the list: select it; a second click soon after on the same one plays it.
    if (screen_ == Screen::WorldList) {
        if (const int w = hoveredWorld(); w >= 0) {
            const double now = glfwGetTime();
            const bool twice = w == lastClickWorld_ && now - lastClickTime_ < kDoubleClickSeconds;
            selectedWorld_ = w;
            lastClickWorld_ = w;
            lastClickTime_ = twice ? -1.0 : now;
            if (twice) click(kPlaySelected, out);
            return;
        }
    }

    for (const Button& b : buttons()) {
        if (!b.enabled || !inside(c, b.x, b.y, b.w, b.h)) continue;
        click(b.id, out);
        return;
    }
    if (fieldCount() > 0) focused_ = -1;  // clicked elsewhere
}

void Gui::cursor(double x, double y, std::vector<Action>* out) {
    cursorX_ = x, cursorY_ = y;
    if (sliderDrag_ >= 0) {
        const std::vector<Button> list = buttons();
        if (const Button* s = findButton(list, sliderDrag_)) sliderValue_ = sliderValueAt(*s, cursorGui().x);
        if (out && sliderDrag_ != kGuiScale) commitSlider(sliderDrag_, sliderValue_, *out);  // live
    }
}

const Gui::Button* Gui::findButton(const std::vector<Button>& list, int id) const {
    for (const Button& b : list)
        if (b.id == id) return &b;
    return nullptr;
}

bool Gui::isSlider(int id) {
    return id == kGuiScale || id == kFov || id == kRenderDistance || id == kShadowDistance;
}

void Gui::sliderRange(int id, int& lo, int& hi) const {
    switch (id) {
        case kFov: lo = VideoSettings::kMinFov, hi = VideoSettings::kMaxFov; break;
        case kRenderDistance: lo = VideoSettings::kMinRenderDistance, hi = VideoSettings::kMaxRenderDistance; break;
        case kShadowDistance:
            lo = VideoSettings::kMinShadowDistance / VideoSettings::kShadowDistanceStep;
            hi = VideoSettings::kMaxShadowDistance / VideoSettings::kShadowDistanceStep;
            break;
        default: lo = 0, hi = maxScale_; break;  // GUI Scale: 0 (Auto), 1 .. maxScale_
    }
}

int Gui::sliderStored(int id) const {
    switch (id) {
        case kFov: return video_.fov;
        case kRenderDistance: return video_.renderDistance;
        case kShadowDistance: return video_.shadowDistance / VideoSettings::kShadowDistanceStep;
        default: return guiScalePreference();
    }
}

int Gui::sliderShown(int id) const {
    int lo, hi;
    sliderRange(id, lo, hi);
    return std::clamp(sliderDrag_ == id ? sliderValue_ : sliderStored(id), lo, hi);
}

std::string Gui::sliderLabel(int id, int v) const {
    switch (id) {
        case kFov: return v == 70 ? std::string("FOV: Normal") : "FOV: " + std::to_string(v);
        case kRenderDistance: return "Render Distance: " + std::to_string(v);
        case kShadowDistance: return "Shadow Distance: " + std::to_string(v * VideoSettings::kShadowDistanceStep);
        default: return v == 0 ? std::string("GUI Scale: Auto") : "GUI Scale: " + std::to_string(v);
    }
}

void Gui::commitSlider(int id, int v, std::vector<Action>& out) {
    if (v == sliderStored(id)) return;
    VideoSettings video = video_;
    switch (id) {
        case kFov: video.fov = v; break;
        case kRenderDistance: video.renderDistance = v; break;
        case kShadowDistance: video.shadowDistance = v * VideoSettings::kShadowDistanceStep; break;
        default: out.push_back({Action::Kind::SetGuiScale, Block::Air, v}); return;
    }
    emitVideo(video, out);
}

void Gui::emitVideo(const VideoSettings& v, std::vector<Action>& out) {
    video_ = v;  // shown at once; App echoes it back through setVideoSettings
    Action a{Action::Kind::SetVideo};
    a.video = v;
    out.push_back(std::move(a));
}

int Gui::sliderValueAt(const Button& s, float x) const {
    int lo, hi;
    sliderRange(s.id, lo, hi);
    const float t = std::clamp((x - (s.x + 4)) / (s.w - 8), 0.0f, 1.0f);
    return lo + static_cast<int>(std::lround(t * (hi - lo)));
}

void Gui::drawSlider(UiBuilder& b, const Button& s, bool hover) {
    // The track: a dark recessed bar; the handle: a small button at the value.
    b.rect(s.x, s.y, s.w, s.h, {0, 0, 0, 255});
    b.rect(s.x + 1, s.y + 1, s.w - 2, s.h - 2, {44, 44, 44, 255});
    int lo, hi;
    sliderRange(s.id, lo, hi);
    const float t = hi > lo ? static_cast<float>(sliderShown(s.id) - lo) / (hi - lo) : 0.0f;
    const float hx = std::floor(s.x + t * (s.w - 8));
    drawButton(b, Button{hx, s.y, 8, s.h, "", s.enabled, s.id}, hover && s.enabled);
    const Color text = !s.enabled ? kTextDark : hover ? kTextHover : kTextWhite;
    centeredText(b, s.x + s.w * 0.5f, s.y + std::floor((s.h - 7) * 0.5f), fitText(s.label, s.w - 6), text);
}

void Gui::scroll(double dy, std::vector<Action>& out) {
    if (dy == 0.0) return;
    if ((screen_ == Screen::Options || screen_ == Screen::VideoSettings) && sliderDrag_ < 0) {
        for (const Button& s : buttons()) {  // the wheel over a slider steps it
            if (!isSlider(s.id) || !s.enabled || !inside(cursorGui(), s.x, s.y, s.w, s.h)) continue;
            int lo, hi;
            sliderRange(s.id, lo, hi);
            commitSlider(s.id, std::clamp(sliderShown(s.id) + (dy > 0.0 ? 1 : -1), lo, hi), out);
            return;
        }
    }
    if (screen_ == Screen::Inventory) scrollRow_ = std::clamp(scrollRow_ + (dy > 0.0 ? -1 : 1), 0, maxScroll());
    if (screen_ == Screen::WorldList) listScroll_ = std::clamp(listScroll_ + (dy > 0.0 ? -1 : 1), 0, maxListScroll());
}

void Gui::character(unsigned codepoint) {
    if (focused_ < 0 || focused_ >= fieldCount()) return;
    if (codepoint < 32 || codepoint > 126) return;  // the pixel font has printable ASCII only
    TextField& f = fields_[focused_];
    if (f.text.size() >= f.maxLength) return;
    f.text.insert(f.caret, 1, static_cast<char>(codepoint));
    ++f.caret;
}

void Gui::key(int key, int action, int mods, const HotbarState& hotbar, std::vector<Action>& out) {
    (void)hotbar;
    if (action != GLFW_PRESS && action != GLFW_REPEAT) return;

    // Editing the focused text field (held keys repeat).
    if (focused_ >= 0 && focused_ < fieldCount()) {
        TextField& f = fields_[focused_];
        switch (key) {
            case GLFW_KEY_BACKSPACE:
                if (f.caret > 0) f.text.erase(--f.caret, 1);
                return;
            case GLFW_KEY_DELETE:
                if (f.caret < f.text.size()) f.text.erase(f.caret, 1);
                return;
            case GLFW_KEY_LEFT:
                if (f.caret > 0) --f.caret;
                return;
            case GLFW_KEY_RIGHT:
                if (f.caret < f.text.size()) ++f.caret;
                return;
            case GLFW_KEY_HOME: f.caret = 0; return;
            case GLFW_KEY_END: f.caret = f.text.size(); return;
            case GLFW_KEY_V:
                if (mods & GLFW_MOD_CONTROL) {
                    if (const char* clip = glfwGetClipboardString(nullptr))
                        for (const char* p = clip; *p; ++p) character(static_cast<unsigned char>(*p));
                    return;
                }
                break;
            default: break;
        }
    }
    if (action != GLFW_PRESS) return;

    if (key == GLFW_KEY_TAB && fieldCount() > 0) {
        focused_ = (focused_ + 1) % fieldCount();
        fields_[focused_].caret = fields_[focused_].text.size();
        return;
    }
    if (key == GLFW_KEY_ENTER || key == GLFW_KEY_KP_ENTER) {
        submit(out);
        return;
    }
    if (key == GLFW_KEY_ESCAPE) {
        switch (screen_) {
            case Screen::Options:
            case Screen::Controls: open(optionsParent_); break;
            case Screen::VideoSettings: open(Screen::Options); break;
            case Screen::Title:
            case Screen::Loading: break;
            case Screen::WorldList: open(Screen::Title); break;
            case Screen::CreateWorld:
            case Screen::EditWorld:
            case Screen::DeleteWorld: open(Screen::WorldList); break;
            default: out.push_back({Action::Kind::Resume}); break;
        }
        return;
    }
    if (screen_ == Screen::WorldList) {
        const int n = static_cast<int>(worlds_.size());
        if (n > 0 && (key == GLFW_KEY_UP || key == GLFW_KEY_DOWN)) {
            selectedWorld_ = selectedWorld_ < 0 ? 0 : std::clamp(selectedWorld_ + (key == GLFW_KEY_UP ? -1 : 1), 0, n - 1);
            scrollToSelection();
        } else if (key == GLFW_KEY_DELETE && selected()) {
            open(Screen::DeleteWorld);
        }
        return;
    }
    if (screen_ != Screen::Inventory) return;
    if (key == GLFW_KEY_E) {
        out.push_back({Action::Kind::Resume});
    } else if (key >= GLFW_KEY_1 && key <= GLFW_KEY_9) {
        // Over an item, a number key puts it in that slot; elsewhere it selects the slot.
        const int slot = key - GLFW_KEY_1;
        const int item = hoveredItem();
        out.push_back({Action::Kind::SetHotbar, item >= 0 ? items()[item] : Block::Air, slot});
    }
}

void Gui::drawButton(UiBuilder& b, const Button& button, bool hover) {
    const float x = button.x, y = button.y, w = button.w, h = button.h;
    b.rect(x, y, w, h, {0, 0, 0, 255});  // outline
    if (!button.enabled) {
        b.rect(x + 1, y + 1, w - 2, h - 2, {44, 44, 44, 255});
    } else {
        const Color fill = hover ? Color{120, 132, 196, 255} : Color{111, 111, 111, 255};
        const Color lit = hover ? Color{176, 186, 236, 255} : Color{170, 170, 170, 255};
        const Color dark = hover ? Color{72, 80, 132, 255} : Color{70, 70, 70, 255};
        b.rect(x + 1, y + 1, w - 2, h - 2, fill);
        b.rect(x + 1, y + 1, w - 2, 1, lit);
        b.rect(x + 1, y + 2, 1, h - 3, lit);
        b.rect(x + 1, y + h - 3, w - 2, 2, dark);
        b.rect(x + w - 2, y + 2, 1, h - 5, dark);
        if (hover) b.frame(x, y, w, h, 1, {255, 255, 255, 255});
    }
    const Color text = !button.enabled ? kTextDisabled : hover ? kTextHover : kTextWhite;
    centeredText(b, x + w * 0.5f, y + std::floor((h - 7) * 0.5f), fitText(button.label, w - 6), text);
}

void Gui::drawField(UiBuilder& b, const TextField& f, bool focused, const char* placeholder) {
    b.rect(f.x, f.y, f.w, f.h, focused ? Color{255, 255, 255, 255} : Color{160, 160, 160, 255});
    b.rect(f.x + 1, f.y + 1, f.w - 2, f.h - 2, {0, 0, 0, 255});
    const float ty = f.y + std::floor((f.h - 7) * 0.5f);
    if (f.text.empty() && !focused && placeholder) b.text(f.x + 4, ty, placeholder, {100, 100, 100, 255}, false);
    b.text(f.x + 4, ty, f.text, kTextWhite);
    if (focused && std::fmod(glfwGetTime(), 1.0) < 0.5) {  // blinking caret
        const float cx = f.x + 4 + UiBuilder::textWidth(std::string_view(f.text).substr(0, f.caret));
        if (f.caret == f.text.size()) b.text(cx, ty, "_", kTextWhite);
        else b.rect(cx - 1, ty - 1, 1, 10, {224, 224, 224, 255});
    }
}

void Gui::drawDirt(UiBuilder& b, float x, float y, float w, float h, uint8_t shade) {
    for (float ty = y; ty < y + h; ty += 32.0f)
        for (float tx = x; tx < x + w; tx += 32.0f) b.blockTile(tx, ty, 32.0f, Block::Dirt, {shade, shade, shade, 255});
}

void Gui::drawTitle(UiBuilder& b, std::vector<UiVertex>& out) {
    // The logo: the pixel font at 4x (3x on narrow screens), over a darker copy one logo pixel down and right.
    const char* logo = "WORLDTHING";
    const float big = virtualW_ >= 300.0f ? 4.0f : 3.0f;
    const float lw = UiBuilder::textWidth(logo) * big;
    const float lx = std::floor((virtualW_ - lw) * 0.5f);
    const float ly = std::max(12.0f, std::floor(virtualH_ / 4.0f) - 32.0f);
    UiBuilder L(out, glm::vec2(lx, ly) * static_cast<float>(scale_), static_cast<float>(scale_) * big);
    L.text(1, 1, logo, {36, 36, 40, 255}, false);
    L.text(0, 0, logo, {232, 232, 236, 255}, false);

    // The splash, under the logo's right end.
    const float sw = UiBuilder::textWidth(splash_);
    const float sx = std::clamp(std::floor(lx + lw * 0.78f - sw * 0.5f), 2.0f, virtualW_ - sw - 2.0f);
    const float pulse = 0.85f + 0.15f * std::abs(std::sin(static_cast<float>(glfwGetTime()) * 3.0f));
    b.text(sx, ly + 8 * big + 4, splash_, {255, 255, static_cast<uint8_t>(85 * pulse), 255});

    b.text(2, virtualH_ - 10, "WorldThing 0.1 (dev)", kTextWhite);
    const char* right = "A voxel planet";
    b.text(virtualW_ - UiBuilder::textWidth(right) - 2, virtualH_ - 10, right, kTextWhite);
}

void Gui::drawWorldList(UiBuilder& b, std::vector<UiVertex>& out) {
    const float cx = std::floor(virtualW_ * 0.5f);
    centeredText(b, cx, 10, "Select World", kTextTitle);
    const ListLayout l = listLayout();
    const float listH = l.rows * l.rowH;
    b.rect(0, l.y - 4, virtualW_, listH + 6, {0, 0, 0, 120});
    b.rect(0, l.y - 5, virtualW_, 1, {0, 0, 0, 200});
    b.rect(0, l.y + listH + 2, virtualW_, 1, {255, 255, 255, 48});
    if (worlds_.empty()) centeredText(b, cx, l.y + 20, "No worlds yet. Create one!", kTextGrey);

    const int hovered = hoveredWorld();
    for (int r = 0; r < l.rows; ++r) {
        const int index = listScroll_ + r;
        if (index >= static_cast<int>(worlds_.size())) break;
        const WorldInfo& w = worlds_[index];
        const float x = l.x, y = l.y + r * l.rowH;
        if (index == selectedWorld_) {
            b.rect(x - 2, y - 2, l.w + 4, l.rowH, {128, 128, 128, 255});
            b.rect(x - 1, y - 1, l.w + 2, l.rowH - 2, {0, 0, 0, 255});
        } else if (index == hovered) {
            b.rect(x - 2, y - 2, l.w + 4, l.rowH, {255, 255, 255, 28});
        }
        UiBuilder icon(out, glm::vec2(x, y) * static_cast<float>(scale_), static_cast<float>(scale_) * 2.0f);
        icon.itemIcon(0, 0, Block::Grass);
        const float tw = l.w - 36;
        b.text(x + 35, y + 1, fitText(w.name, tw), kTextWhite);
        b.text(x + 35, y + 12, fitText(w.folder + " (" + formatDate(w.lastPlayed) + ")", tw), kTextDark, false);
        if (w.generatorVersion != kWorldGenVersion) {
            b.text(x + 35, y + 23, fitText("Older world generator: terrain may differ", tw), kTextRed, false);
        } else {
            const std::string mode = w.mode == GameMode::Creative ? "Creative Mode" : "Survival Mode";
            b.text(x + 35, y + 23, fitText(mode + ", Seed: " + std::to_string(w.seed), tw), kTextDark, false);
        }
    }

    // Scroll bar, when the list is longer than the panel.
    if (const int maxS = maxListScroll(); maxS > 0) {
        const float bx = l.x + l.w + 6, total = static_cast<float>(worlds_.size());
        const float thumbH = std::max(8.0f, std::floor(listH * l.rows / total));
        const float thumbY = l.y + std::floor((listH - thumbH) * listScroll_ / maxS);
        b.rect(bx, l.y, 6, listH, {0, 0, 0, 255});
        b.rect(bx, thumbY, 6, thumbH, {128, 128, 128, 255});
        b.rect(bx, thumbY, 5, thumbH - 1, {192, 192, 192, 255});
    }
    if (!message_.empty()) centeredText(b, cx, virtualH_ - 62, fitText(message_, virtualW_ - 8), kTextRed);
}

void Gui::drawInventory(UiBuilder& b, const HotbarState& hotbar) {
    float px, py;
    inventoryLayout(px, py);
    b.panel(px, py, kPanelW, kPanelH);
    b.text(px + 8, py + 6, "Item Selection", {64, 64, 64, 255}, false);

    const std::vector<Block>& list = items();
    const int hovered = hoveredItem();
    for (int r = 0; r < kRows; ++r)
        for (int c = 0; c < kCols; ++c) {
            const float x = px + kGridX + c * kSlot, y = py + kGridY + r * kSlot;
            b.slot(x, y);
            const int index = (r + scrollRow_) * kCols + c;
            if (index < static_cast<int>(list.size())) b.itemIcon(x + 1, y + 1, list[index]);
            if (index == hovered) b.rect(x + 1, y + 1, 16, 16, {255, 255, 255, 110});
        }

    // Scroll bar: a recessed track and a raised thumb sized to the visible fraction.
    const float tx = px + kBarX, ty = py + kGridY, th = kRows * kSlot;
    b.rect(tx, ty, kBarW, th, {55, 55, 55, 255});
    b.rect(tx + 1, ty + 1, kBarW - 1, th - 1, {255, 255, 255, 255});
    b.rect(tx + 1, ty + 1, kBarW - 2, th - 2, {139, 139, 139, 255});
    const int rows = std::max(kRows, (static_cast<int>(list.size()) + kCols - 1) / kCols);
    const float thumbH = std::max(15.0f, std::floor((th - 2) * kRows / rows));
    const float thumbY = ty + 1 + (maxScroll() > 0 ? std::floor((th - 2 - thumbH) * scrollRow_ / maxScroll()) : 0.0f);
    b.panel(tx + 1, thumbY, kBarW - 2, thumbH);
    for (float gy = thumbY + std::floor(thumbH * 0.5f) - 3; gy <= thumbY + std::floor(thumbH * 0.5f) + 3; gy += 2)
        b.rect(tx + 3, gy, kBarW - 6, 1, {120, 120, 120, 255});  // grip lines

    // The hotbar row, the selected slot framed.
    const int hoverSlot = hoveredHotbarSlot();
    for (int i = 0; i < kHotbarSlots; ++i) {
        const float x = px + kGridX + i * kSlot, y = py + kHotbarY;
        b.slot(x, y);
        b.itemIcon(x + 1, y + 1, hotbar.slots[i]);
        if (i == hoverSlot) b.rect(x + 1, y + 1, 16, 16, {255, 255, 255, 110});
    }
    const int sel = std::clamp(hotbar.selected, 0, kHotbarSlots - 1);
    b.frame(px + kGridX + sel * kSlot - 1, py + kHotbarY - 1, kSlot + 2, kSlot + 2, 2, {255, 255, 255, 255});

    // Tooltip: the hovered item's name beside the cursor.
    Block tip = Block::Air;
    if (hovered >= 0) tip = list[hovered];
    else if (hoverSlot >= 0) tip = hotbar.slots[hoverSlot];
    if (tip != Block::Air) {
        const char* name = blockDisplayName(tip);
        const glm::vec2 c = cursorGui();
        const float w = UiBuilder::textWidth(name);
        float x = std::floor(c.x) + 12, y = std::floor(c.y) - 12;
        if (x + w + 4 > virtualW_) x = std::floor(c.x) - 16 - w;
        b.rect(x - 3, y - 4, w + 6, 16, {16, 0, 16, 240});
        b.frame(x - 2, y - 3, w + 4, 14, 1, {80, 0, 255, 120});
        b.text(x, y, name, {255, 255, 255, 255});
    }
}

void Gui::build(uint32_t width, uint32_t height, const HotbarState& hotbar, std::vector<UiVertex>& out) {
    scale_ = guiScale(width, height);
    maxScale_ = maxGuiScale(width, height);
    virtualW_ = static_cast<float>(width) / static_cast<float>(scale_);
    virtualH_ = static_cast<float>(height) / static_cast<float>(scale_);
    if (screen_ == Screen::None) return;
    layoutFields();

    UiBuilder b(out, glm::vec2(0.0f), static_cast<float>(scale_));
    const float cx = std::floor(virtualW_ * 0.5f);
    switch (screen_) {
        case Screen::Loading: drawDirt(b, 0, 0, virtualW_, virtualH_, 64); break;
        case Screen::Title: b.rect(0, 0, virtualW_, virtualH_, {0, 0, 0, 40}); break;
        case Screen::Inventory: b.rect(0, 0, virtualW_, virtualH_, {12, 12, 16, 150}); break;
        default: b.rect(0, 0, virtualW_, virtualH_, {12, 12, 16, pausesGame() ? uint8_t(176) : uint8_t(150)}); break;
    }

    if (screen_ == Screen::Inventory) {
        drawInventory(b, hotbar);
        return;
    }
    if (screen_ == Screen::Loading) {
        const float y = std::floor(virtualH_ * 0.5f);
        centeredText(b, cx, y - 24, loadingTitle_, kTextTitle);
        centeredText(b, cx, y - 10, loadingDetail_, kTextGrey);
        if (loadingProgress_ >= 0.0f) {
            const float p = std::clamp(loadingProgress_, 0.0f, 1.0f);
            b.rect(cx - 100, y + 6, 200, 4, {128, 128, 128, 255});
            b.rect(cx - 100, y + 6, std::floor(200 * p), 4, {128, 255, 128, 255});
        }
        return;
    }

    const std::vector<Button> list = buttons();
    const float top = formTop(virtualH_);
    switch (screen_) {
        case Screen::Pause: centeredText(b, cx, list.front().y - 20, "Game Menu", kTextTitle); break;
        case Screen::Options:
        case Screen::Controls: {
            const float t = list.front().y;
            centeredText(b, cx, std::max(4.0f, t - 26), screen_ == Screen::Options ? "Options" : "Controls", kTextTitle);
            if (screen_ == Screen::Controls)
                centeredText(b, cx, std::max(14.0f, t - 13), "- Under construction -", kTextYellow);
            break;
        }
        case Screen::VideoSettings: {
            const float t = list.front().y;
            centeredText(b, cx, std::max(4.0f, t - 20), "Video Settings", kTextTitle);
            break;
        }
        case Screen::Title: drawTitle(b, out); break;
        case Screen::WorldList: drawWorldList(b, out); break;
        case Screen::CreateWorld: {
            centeredText(b, cx, 12 + top, "Create New World", kTextTitle);
            b.text(cx - 100, 32 + top, "World Name", kTextGrey);
            std::string name = trimmed(fields_[0].text);
            if (name.empty()) name = "New World";
            if (name != folderPreviewFor_) {  // the folder the world would get (checks the disk: only on change)
                folderPreviewFor_ = name;
                folderPreview_ = saves::uniqueFolder(name);
            }
            b.text(cx - 100, 66 + top, fitText("Will be saved in: " + folderPreview_, 200), kTextDark, false);
            if (createMode_ == GameMode::Creative) {
                centeredText(b, cx, 103 + top, "Unlimited resources, free flying and", kTextGrey);
                centeredText(b, cx, 113 + top, "destroy blocks instantly", kTextGrey);
            } else {
                centeredText(b, cx, 103 + top, "Survival is coming soon!", kTextYellow);
                centeredText(b, cx, 113 + top, "Only Creative can be played for now", kTextYellow);
            }
            b.text(cx - 100, 128 + top, "Seed for the World Generator", kTextGrey);
            centeredText(b, cx, 162 + top, "Leave blank for a random seed", kTextDark);
            break;
        }
        case Screen::EditWorld: {
            centeredText(b, cx, 12 + top, "Edit World", kTextTitle);
            b.text(cx - 100, 40 + top, "World Name", kTextGrey);
            if (const WorldInfo* w = selected()) {
                b.text(cx - 100, 80 + top, "Seed: " + std::to_string(w->seed), kTextGrey);
                b.text(cx - 100, 92 + top, fitText("Folder: " + w->folder, 200), kTextDark, false);
                b.text(cx - 100, 104 + top, "Created: " + formatDate(w->created), kTextDark, false);
            }
            break;
        }
        case Screen::DeleteWorld: {
            const float y = std::floor(virtualH_ * 0.5f);
            centeredText(b, cx, y - 30, "Are you sure you want to delete this world?", kTextTitle);
            const std::string name = selected() ? selected()->name : std::string();
            centeredText(b, cx, y - 16, fitText("'" + name + "' will be lost forever! (A long time!)", virtualW_ - 8),
                         kTextGrey);
            break;
        }
        default: break;
    }

    const glm::vec2 c = cursorGui();
    for (const Button& button : list) {
        const bool hover = button.enabled && inside(c, button.x, button.y, button.w, button.h);
        if (isSlider(button.id)) drawSlider(b, button, hover || sliderDrag_ == button.id);
        else drawButton(b, button, hover);
    }
    for (int i = 0; i < fieldCount(); ++i)
        drawField(b, fields_[i], i == focused_, screen_ == Screen::CreateWorld && i == 1 ? "Random" : nullptr);
}
