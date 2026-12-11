#pragma once

#include "Hud.h"
#include "Settings.h"
#include "World.h"

#include <cstdint>
#include <string>
#include <vector>

// Full-screen menus drawn with the HUD's pixel-art builder.
// - In game: the pause menu, the options, video settings and controls screens, the creative item selection.
// - Front end: the title screen (over the live showcase world), the world list, Create World, Edit World, the
//   delete confirmation and the loading screen.
// Layout, hover, clicks and text entry live here, as do the save-folder chores the list does by itself (listing,
// renaming, deleting). What needs the engine (playing or creating a world, quitting, the hotbar) is reported as
// Actions for App and the scripts to carry out.
class Gui {
public:
    enum class Screen {
        None, Pause, Options, VideoSettings, Controls, Inventory,
        Title, WorldList, CreateWorld, EditWorld, DeleteWorld, Loading,
    };

    struct Action {
        enum class Kind {
            Resume, Quit, SetHotbar, PlayWorld, CreateWorld, QuitToTitle, SetDisplayMode, SetGuiScale, SetVideo,
            SetWeather
        } kind;
        Action(Kind k, Block b = Block::Air, int s = 0) : kind(k), block(b), slot(s) {}
        Block block = Block::Air;  // SetHotbar: the item to put in the slot, Air to only select it
        int slot = 0;  // SetDisplayMode: the DisplayMode; SetGuiScale: the scale (0 = auto); SetWeather: Weather::Override
        std::string folder;                 // PlayWorld
        std::string name, seedText;         // CreateWorld
        GameMode mode = GameMode::Creative;  // CreateWorld
        VideoSettings video;                 // SetVideo: all of them, one changed
    };

    Gui();

    Screen screen() const { return screen_; }
    void setWeather(int override) { weather_ = override; }
    bool isOpen() const { return screen_ != Screen::None; }
    // The pause menu and its sub-screens stop the world; the item selection does not.
    bool pausesGame() const {
        return screen_ == Screen::Pause ||
               ((screen_ == Screen::Options || screen_ == Screen::VideoSettings || screen_ == Screen::Controls) &&
                optionsParent_ == Screen::Pause);
    }

    // Opening the world list re-reads the saves; Create World starts from fresh fields.
    void open(Screen s);
    void close() { open(Screen::None); }

    // Input while a screen is open. The cursor is in framebuffer pixels.
    // While a video slider is dragged, cursor moves apply it live: its actions go to out, when given.
    void cursor(double x, double y, std::vector<Action>* out = nullptr);
    void mouseButton(int button, int action, const HotbarState& hotbar, std::vector<Action>& out);
    void scroll(double dy, std::vector<Action>& out);
    void key(int key, int action, int mods, const HotbarState& hotbar, std::vector<Action>& out);
    void character(unsigned codepoint);  // typed text (GLFW's char callback)

    // Appends the open screen's geometry (nothing when closed) for a width x height framebuffer.
    void build(uint32_t width, uint32_t height, const HotbarState& hotbar, std::vector<UiVertex>& out);

    // State the menus show.
    void setWorldSaved(bool saved) { worldSaved_ = saved; }
    void setDisplayMode(DisplayMode m) { displayMode_ = m; }  // the options screen's Display button
    void setVideoSettings(const VideoSettings& v) { video_ = v; }  // what the video settings screen shows
    void setLoading(std::string title, std::string detail, float progress);  // progress < 0: no bar
    void setMessage(std::string message) { message_ = std::move(message); }  // shown on the world list (errors)
    void selectWorld(const std::string& folder);  // debug screenshots: the world list's selection

    // Every item the item selection offers, in display order.
    static const std::vector<Block>& items();

private:
    struct Button {
        float x, y, w, h;
        std::string label;
        bool enabled;
        int id;
    };
    enum ButtonId {
        kBack, kOptions, kControls, kQuitToTitle, kDone, kDisabled,
        kSingleplayer, kQuitGame,
        kPlaySelected, kCreateNew, kEdit, kDelete, kCancel,
        kGameMode, kCreate, kSaveEdit, kConfirmDelete, kDisplayMode, kGuiScale,
        kVideoSettings, kVideoDone, kPreset, kFov, kRenderDistance, kVsync, kShadows, kShadowDistance, kClouds,
        kAntiAliasing, kBloom, kParticles, kWater, kWeather,
    };

    struct TextField {
        std::string text;
        size_t caret = 0;
        size_t maxLength = 32;
        float x = 0, y = 0, w = 200, h = 20;  // layout, set by layoutFields()
    };

    // Layout in GUI pixels for the current screen, from the last frame's size.
    std::vector<Button> buttons() const;
    void layoutFields();
    int fieldCount() const;  // text fields on the current screen (Create World 2, Edit World 1)
    glm::vec2 cursorGui() const;
    void inventoryLayout(float& x, float& y) const;  // panel origin
    int hoveredItem() const;                         // index into items(), or -1
    int hoveredHotbarSlot() const;                   // 0..8, or -1
    int maxScroll() const;
    void click(int id, std::vector<Action>& out);
    void submit(std::vector<Action>& out);  // Enter: the screen's main button
    void refreshWorlds();
    const WorldInfo* selected() const;

    // World list geometry.
    struct ListLayout {
        float x, y, w, rowH;
        int rows;  // visible
    };
    ListLayout listLayout() const;
    int hoveredWorld() const;  // index into worlds_, or -1
    int maxListScroll() const;
    void scrollToSelection();

    void drawButton(UiBuilder& b, const Button& button, bool hover);
    // Sliders step through whole values lo .. hi (sliderRange) and are dragged or scrolled. GUI Scale (Auto, 1, 2,
    // ... maxScale_) applies on release, since the layout (and the slider under the cursor) moves with the scale;
    // the video sliders apply live while dragging.
    static bool isSlider(int id);
    void sliderRange(int id, int& lo, int& hi) const;
    int sliderStored(int id) const;  // the setting's current value, in slider steps
    int sliderShown(int id) const;   // the drag's value while dragging that slider, else the stored one
    std::string sliderLabel(int id, int v) const;
    void commitSlider(int id, int v, std::vector<Action>& out);  // emits the action when v differs from stored
    void drawSlider(UiBuilder& b, const Button& slider, bool hover);
    int sliderValueAt(const Button& slider, float x) const;
    void emitVideo(const VideoSettings& v, std::vector<Action>& out);  // a SetVideo action, mirrored at once
    const Button* findButton(const std::vector<Button>& list, int id) const;
    void drawInventory(UiBuilder& b, const HotbarState& hotbar);
    void drawField(UiBuilder& b, const TextField& f, bool focused, const char* placeholder);
    void drawTitle(UiBuilder& b, std::vector<UiVertex>& out);
    void drawWorldList(UiBuilder& b, std::vector<UiVertex>& out);
    void drawDirt(UiBuilder& b, float x, float y, float w, float h, uint8_t shade);

    Screen screen_ = Screen::None;
    Screen optionsParent_ = Screen::Pause;  // where Options / Controls go back to
    double cursorX_ = 0.0, cursorY_ = 0.0;
    int scale_ = 1;
    int maxScale_ = 1;        // the largest GUI scale that fits the framebuffer
    int sliderDrag_ = -1;     // the ButtonId of the slider being dragged, or -1
    int sliderValue_ = 0;     // while dragging
    float virtualW_ = 320.0f, virtualH_ = 240.0f;  // framebuffer size in GUI pixels
    int scrollRow_ = 0;

    bool worldSaved_ = true;
    DisplayMode displayMode_ = DisplayMode::Windowed;
    VideoSettings video_;
    int weather_ = 0;  // the forced weather (Weather::Override), shown in Video Settings
    std::string splash_;

    std::vector<WorldInfo> worlds_;
    int selectedWorld_ = -1;
    int listScroll_ = 0;  // first visible row
    double lastClickTime_ = -1.0;
    int lastClickWorld_ = -1;
    std::string message_;

    TextField fields_[2];
    int focused_ = 0;  // index into fields_, or -1
    GameMode createMode_ = GameMode::Creative;
    std::string folderPreviewFor_, folderPreview_;  // "Will be saved in:" for the name it was worked out for

    std::string loadingTitle_, loadingDetail_;
    float loadingProgress_ = -1.0f;
};
