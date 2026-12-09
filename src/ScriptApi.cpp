// Native side of the scripting API: thin adapters from the C ABI in ScriptApi.h onto engine objects.

#include "ScriptHost.h"

#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>

#include <algorithm>
#include <cstdio>
#include <unordered_set>

namespace {

ScriptContext* g_ctx = nullptr;

glm::dvec3 toGlm(const WtDouble3& v) { return {v.x, v.y, v.z}; }
WtDouble3 toWt(const glm::dvec3& v) { return {v.x, v.y, v.z}; }
WtCell toWt(const BlockCell& c) { return {c.face, c.i, c.j, c.k}; }

bool validBlock(uint8_t b) { return b < static_cast<uint8_t>(Block::Count); }

void apiLog(int32_t level, const char* utf8, int32_t length) {
    static const char* const kPrefix[] = {"[script] ", "[script warning] ", "[script error] "};
    std::FILE* out = level > 0 ? stderr : stdout;
    std::fprintf(out, "%s%.*s\n", kPrefix[level < 0 ? 0 : level > 2 ? 2 : level], static_cast<int>(length), utf8);
    std::fflush(out);
}

uint8_t apiGetBlock(int32_t face, int32_t i, int32_t j, int32_t k) {
    return static_cast<uint8_t>(g_ctx->terrain->blockAt(face, i, j, k));
}

void apiSetBlock(int32_t face, int32_t i, int32_t j, int32_t k, uint8_t block) {
    if (!validBlock(block) || face < 0 || face >= 6) return;
    g_ctx->terrain->setBlock(face, i, j, k, static_cast<Block>(block));
    g_ctx->lod->invalidateColumn(face, i, j);
}

void apiSetBlocks(const WtBlockEdit* edits, int32_t count) {
    std::unordered_set<uint64_t> columns;
    for (int32_t n = 0; n < count; ++n) {
        const WtBlockEdit& e = edits[n];
        if (!validBlock(e.block) || e.cell.face < 0 || e.cell.face >= 6) continue;
        g_ctx->terrain->setBlock(e.cell.face, e.cell.i, e.cell.j, e.cell.k, static_cast<Block>(e.block));
        const planet::Column c = planet::wrapColumn(e.cell.face, e.cell.i, e.cell.j);
        if (columns.insert(planet::columnKey(c)).second) g_ctx->lod->invalidateColumn(c.face, c.i, c.j);
    }
}

int32_t apiColumnHeight(int32_t face, int32_t i, int32_t j) {
    const planet::Column c = planet::wrapColumn(face, i, j);
    return g_ctx->terrain->columnHeight(c.face, c.i, c.j);
}

void apiWorldToLattice(const WtDouble3* position, WtLatticePos* out) {
    const planet::LatticePos lp = planet::worldToLattice(toGlm(*position));
    *out = {lp.face, 0, lp.u, lp.v, lp.k};
}

void apiLatticeToWorld(int32_t face, double u, double v, double k, WtDouble3* out) {
    *out = toWt(planet::latticeToWorld(face, u, v, k));
}

int32_t apiRaycast(const WtDouble3* origin, const WtDouble3* dir, double maxDistance, WtRayHit* out) {
    const glm::dvec3 d = toGlm(*dir);
    if (glm::length(d) < 1e-12) return 0;
    const auto hit = raycastBlocks(*g_ctx->terrain, toGlm(*origin), glm::normalize(d), maxDistance);
    if (!hit) return 0;
    *out = {toWt(hit->hit), hit->before ? toWt(*hit->before) : WtCell{}, hit->before ? 1 : 0, 0};
    return 1;
}

void apiGetPlayer(WtPlayerState* out) {
    const Player& p = *g_ctx->player;
    *out = {
        .position = toWt(p.position()),
        .velocity = toWt(p.velocity()),
        .up = toWt(p.up()),
        .forward = toWt(p.forward()),
        .lookDir = toWt(p.lookDir()),
        .eye = toWt(p.eye()),
        .camera = toWt(p.cameraPos()),
        .altitude = p.altitude(),
        .flying = p.flying,
        .thirdPerson = static_cast<int32_t>(p.cameraMode),
        .onGround = p.onGround(),
        .inWater = p.inWater(),
    };
}

void apiSetPlayerInput(const WtPlayerInput* in) {
    g_ctx->playerInput = {
        .forward = in->forward != 0,
        .back = in->back != 0,
        .left = in->left != 0,
        .right = in->right != 0,
        .jump = in->jump != 0,
        .down = in->down != 0,
        .sprint = in->sprint != 0,
        .lookDx = in->lookDx,
        .lookDy = in->lookDy,
    };
}

void apiSetFlying(int32_t flying) { g_ctx->player->flying = flying != 0; }
// 0 = first person, 1 = third person from behind, 2 = from the front (F5's cycle).
void apiSetThirdPerson(int32_t mode) { g_ctx->player->cameraMode = static_cast<Player::CameraMode>(std::clamp(mode, 0, 2)); }

int32_t apiPlayerOverlapsCell(const WtCell* c) {
    return g_ctx->player->overlaps(BlockCell{c->face, c->i, c->j, c->k}) ? 1 : 0;
}

int32_t apiIsKeyDown(int32_t key) {
    if (key < GLFW_KEY_SPACE || key > GLFW_KEY_LAST) return 0;
    return glfwGetKey(g_ctx->window, key) == GLFW_PRESS ? 1 : 0;
}

int32_t apiIsMouseButtonDown(int32_t button) {
    if (button < 0 || button > GLFW_MOUSE_BUTTON_LAST) return 0;
    return glfwGetMouseButton(g_ctx->window, button) == GLFW_PRESS ? 1 : 0;
}

void apiSetStatusText(const char* utf8, int32_t length) { g_ctx->status.assign(utf8, static_cast<size_t>(length)); }

void apiSetHotbar(const uint8_t* slots, int32_t count, int32_t selected) {
    HotbarState& h = g_ctx->hotbar;
    const Block held = h.visible ? h.slots[std::clamp(h.selected, 0, kHotbarSlots - 1)] : Block::Air;
    for (int n = 0; n < kHotbarSlots; ++n)
        h.slots[n] = n < count && validBlock(slots[n]) ? static_cast<Block>(slots[n]) : Block::Air;
    h.selected = std::clamp(selected, 0, kHotbarSlots - 1);
    if (h.visible && h.slots[h.selected] != held) h.nameTimer = 2.0f;  // show the newly held item's name
    h.visible = true;
}

int32_t apiGetHotbar(uint8_t* slots, int32_t* selected) {
    const HotbarState& h = g_ctx->hotbar;
    for (int n = 0; n < kHotbarSlots; ++n) slots[n] = static_cast<uint8_t>(h.slots[n]);
    *selected = h.selected;
    return h.visible ? 1 : 0;
}

void apiOpenScreen(int32_t screen) { g_ctx->requestedScreen = screen; }

}  // namespace

WtNativeApi makeNativeApi(ScriptContext& ctx) {
    g_ctx = &ctx;
    return WtNativeApi{
        .version = kScriptApiVersion,
        .structSize = sizeof(WtNativeApi),
        .blockCount = static_cast<uint32_t>(Block::Count),
        .reserved = 0,
        .log = apiLog,
        .getBlock = apiGetBlock,
        .setBlock = apiSetBlock,
        .setBlocks = apiSetBlocks,
        .columnHeight = apiColumnHeight,
        .worldToLattice = apiWorldToLattice,
        .latticeToWorld = apiLatticeToWorld,
        .raycast = apiRaycast,
        .getPlayer = apiGetPlayer,
        .setPlayerInput = apiSetPlayerInput,
        .setFlying = apiSetFlying,
        .setThirdPerson = apiSetThirdPerson,
        .playerOverlapsCell = apiPlayerOverlapsCell,
        .isKeyDown = apiIsKeyDown,
        .isMouseButtonDown = apiIsMouseButtonDown,
        .setStatusText = apiSetStatusText,
        .setHotbar = apiSetHotbar,
        .getHotbar = apiGetHotbar,
        .openScreen = apiOpenScreen,
    };
}
