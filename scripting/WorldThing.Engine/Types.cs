using System.Runtime.InteropServices;

namespace WorldThing;

/// <summary>Double-precision vector. Planet-local positions need doubles: the planet is ~42k blocks across.</summary>
[StructLayout(LayoutKind.Sequential)]
public readonly record struct Double3(double X, double Y, double Z)
{
    public static readonly Double3 Zero = new(0, 0, 0);

    public static Double3 operator +(Double3 a, Double3 b) => new(a.X + b.X, a.Y + b.Y, a.Z + b.Z);
    public static Double3 operator -(Double3 a, Double3 b) => new(a.X - b.X, a.Y - b.Y, a.Z - b.Z);
    public static Double3 operator -(Double3 a) => new(-a.X, -a.Y, -a.Z);
    public static Double3 operator *(Double3 a, double s) => new(a.X * s, a.Y * s, a.Z * s);
    public static Double3 operator *(double s, Double3 a) => a * s;
    public static Double3 operator /(Double3 a, double s) => new(a.X / s, a.Y / s, a.Z / s);

    public static double Dot(Double3 a, Double3 b) => a.X * b.X + a.Y * b.Y + a.Z * b.Z;
    public static Double3 Cross(Double3 a, Double3 b) =>
        new(a.Y * b.Z - a.Z * b.Y, a.Z * b.X - a.X * b.Z, a.X * b.Y - a.Y * b.X);

    public double Length => Math.Sqrt(Dot(this, this));
    public Double3 Normalized => this / Length;

    public override string ToString() => $"({X:0.###}, {Y:0.###}, {Z:0.###})";
}

/// <summary>Block types. Must match <c>enum class Block</c> in src/Terrain.h (checked at startup).</summary>
public enum Block : byte
{
    Air,
    Stone,
    Dirt,
    Grass,
    Sand,
    Snow,
    Water,
    Planks,
    Torch,
    OakLog,
    OakLeaves,
    BirchLog,
    BirchLeaves,
    SpruceLog,
    SpruceLeaves,
    Lava,  // static, no flow; not solid (swum through), not targetable
    // Stone types and ores
    Sandstone,
    Limestone,
    Shale,
    Conglomerate,
    Slate,
    Marble,
    Granite,
    Diorite,
    Basalt,
    Gabbro,
    CoalOre,
    IronOre,
    CopperOre,
    TinOre,
    // Plants (keep contiguous, ShortGrass .. KelpTop): no collision, broken and replaced like Minecraft's grass.
    ShortGrass,
    Fern,
    TallGrassLower,
    TallGrassUpper,
    RedFlower,
    YellowFlower,
    BlueFlower,
    WhiteFlower,
    PurpleFlower,
    SunflowerLower,
    SunflowerUpper,
    DeadBush,
    Seagrass,  // underwater: these three cells count as water too
    Kelp,
    KelpTop,
    DryGrass,  // more land plants (still part of the ShortGrass .. ReedsUpper run)
    Bush,
    ReedsLower,
    ReedsUpper,
    // Biome ground
    RedSand,
    Gravel,
    Mud,
    Clay,
    Podzol,
    CoarseDirt,
    SnowyGrass,
    Ice,
    PackedIce,
    Terracotta,
    TerracottaOrange,
    TerracottaRed,
    TerracottaYellow,
    TerracottaWhite,
    TerracottaBrown,
    Cactus,
    JungleLog,
    JungleLeaves,
    AcaciaLog,
    AcaciaLeaves,
    Count,
}

public static class BlockExtensions
{
    /// <summary>Collides and fills its cell. Torches and plants are not solid: they stand in an open cell.</summary>
    public static bool IsSolid(this Block b) =>
        b != Block.Air && b != Block.Water && b != Block.Lava && b != Block.Torch && !b.IsPlant();

    public static bool IsPlant(this Block b) => b >= Block.ShortGrass && b <= Block.ReedsUpper;
    /// <summary>A sea plant: its cell is water too.</summary>
    public static bool IsWaterlogged(this Block b) => b >= Block.Seagrass && b <= Block.KelpTop;
    public static bool IsWater(this Block b) => b == Block.Water || b.IsWaterlogged();
    public static bool IsTallPlantLower(this Block b) =>
        b == Block.TallGrassLower || b == Block.SunflowerLower || b == Block.ReedsLower;
    public static bool IsTallPlantUpper(this Block b) =>
        b == Block.TallGrassUpper || b == Block.SunflowerUpper || b == Block.ReedsUpper;
    /// <summary>What a cell holding this block becomes when it is broken or replaced: water for sea plants.</summary>
    public static Block Emptied(this Block b) => b.IsWaterlogged() ? Block.Water : Block.Air;
}

/// <summary>A block cell in the cube-sphere lattice: face 0-5, column (I, J), layer K relative to sea level.</summary>
public readonly record struct Cell(int Face, int I, int J, int K)
{
    public Cell Above => this with { K = K + 1 };
    public Cell Below => this with { K = K - 1 };
}

/// <summary>A continuous lattice position (face, u, v, k).</summary>
public readonly record struct LatticePos(int Face, double U, double V, double K);

/// <summary>Result of a block raycast. <see cref="Before"/> is the empty cell just before the hit, if any.</summary>
public readonly record struct RayHit(Cell Hit, Cell? Before);

/// <summary>One block change for <see cref="World.SetBlocks"/>.</summary>
public readonly record struct BlockEdit(Cell Cell, Block Block);

/// <summary>Snapshot of the player, in the planet's rotating frame.</summary>
public readonly record struct PlayerState(
    Double3 Position, Double3 Velocity, Double3 Up, Double3 Forward, Double3 LookDir, Double3 Eye, Double3 Camera,
    double Altitude, bool Flying, bool ThirdPerson, bool OnGround, bool InWater);

/// <summary>Camera views (F5).</summary>
public enum CameraView
{
    FirstPerson = 0,
    ThirdPersonBehind = 1,
    ThirdPersonFront = 2,
}

/// <summary>Movement intent for one frame. The engine simulates the actual motion and collision.</summary>
public struct PlayerInput
{
    public bool Forward, Back, Left, Right, Jump, Down, Sprint;
    public double LookDx, LookDy;  // mouse delta in pixels
}

public enum InputEventType : int
{
    Key = 0,
    MouseButton = 1,
    Scroll = 2,
    /// <summary>From the item selection screen: put <see cref="InputEvent.HotbarBlock"/> in slot
    /// <see cref="InputEvent.HotbarSlot"/> (Air: only select that slot).</summary>
    HotbarSet = 3,
    /// <summary>The game has just entered a world (new or loaded from a save): the terrain, the player and the
    /// hotbar (<see cref="Hud.TryGetHotbar"/>) are now that world's.</summary>
    WorldLoaded = 4,
}

public enum InputAction : int
{
    Release = 0,
    Press = 1,
    Repeat = 2,
}

/// <summary>A key or mouse-button event, delivered in the order it happened this frame.</summary>
[StructLayout(LayoutKind.Sequential)]
public readonly struct InputEvent
{
    public readonly InputEventType Type;
    public readonly int Code;  // Key or MouseButton value
    public readonly InputAction Action;
    public readonly int Mods;

    public Key Key => Type == InputEventType.Key ? (Key)Code : Key.Unknown;
    public MouseButton Button => Type == InputEventType.MouseButton ? (MouseButton)Code : MouseButton.None;
    /// <summary>Mouse wheel: +1 for a notch up (away from you), -1 for down, 0 for other events.</summary>
    public int Scroll => Type == InputEventType.Scroll ? Code : 0;
    public bool IsHotbarSet => Type == InputEventType.HotbarSet;
    public bool IsWorldLoaded => Type == InputEventType.WorldLoaded;
    public Block HotbarBlock => Type == InputEventType.HotbarSet ? (Block)Code : Block.Air;
    public int HotbarSlot => Type == InputEventType.HotbarSet ? Mods : -1;
    public bool IsPress => Action == InputAction.Press;

    public bool Pressed(Key key) => Type == InputEventType.Key && Action == InputAction.Press && Code == (int)key;
    public bool Pressed(MouseButton button) =>
        Type == InputEventType.MouseButton && Action == InputAction.Press && Code == (int)button;
}

public enum MouseButton : int
{
    None = -1,
    Left = 0,
    Right = 1,
    Middle = 2,
}

/// <summary>Keyboard keys (GLFW key codes).</summary>
public enum Key : int
{
    Unknown = -1,
    Space = 32,
    Apostrophe = 39,
    Comma = 44,
    Minus = 45,
    Period = 46,
    Slash = 47,
    D0 = 48, D1, D2, D3, D4, D5, D6, D7, D8, D9,
    Semicolon = 59,
    Equal = 61,
    A = 65, B, C, D, E, F, G, H, I, J, K, L, M, N, O, P, Q, R, S, T, U, V, W, X, Y, Z,
    LeftBracket = 91,
    Backslash = 92,
    RightBracket = 93,
    GraveAccent = 96,
    Escape = 256,
    Enter = 257,
    Tab = 258,
    Backspace = 259,
    Insert = 260,
    Delete = 261,
    Right = 262,
    Left = 263,
    Down = 264,
    Up = 265,
    PageUp = 266,
    PageDown = 267,
    Home = 268,
    End = 269,
    F1 = 290, F2, F3, F4, F5, F6, F7, F8, F9, F10, F11, F12,
    LeftShift = 340,
    LeftControl = 341,
    LeftAlt = 342,
    LeftSuper = 343,
    RightShift = 344,
    RightControl = 345,
    RightAlt = 346,
    RightSuper = 347,
}
