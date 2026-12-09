// The gameplay-facing API. Everything here runs on the main thread, inside the engine's per-frame
// script update. Calls go straight to C++ through function pointers: no marshalling, no allocation.

using System.Text;
using WorldThing.Interop;

namespace WorldThing;

/// <summary>Block storage and lattice queries. Storage, meshing and rendering live in C++.</summary>
public static unsafe class World
{
    public static Block GetBlock(Cell c) => (Block)Native.Api.GetBlock(c.Face, c.I, c.J, c.K);

    /// <summary>Sets one block; the affected meshes rebuild automatically.</summary>
    public static void SetBlock(Cell c, Block block) => Native.Api.SetBlock(c.Face, c.I, c.J, c.K, (byte)block);

    /// <summary>Sets many blocks in one call; each touched column is rebuilt once. Prefer this for structures.</summary>
    public static void SetBlocks(ReadOnlySpan<BlockEdit> edits)
    {
        const int Batch = 256;
        WtBlockEdit* buffer = stackalloc WtBlockEdit[Batch];
        for (int start = 0; start < edits.Length; start += Batch)
        {
            int n = Math.Min(Batch, edits.Length - start);
            for (int i = 0; i < n; i++)
            {
                BlockEdit e = edits[start + i];
                buffer[i] = new WtBlockEdit { Cell = ToWt(e.Cell), Block = (byte)e.Block };
            }
            Native.Api.SetBlocks(buffer, n);
        }
    }

    /// <summary>Surface height (layer of the first air block above the generated terrain) of a column.</summary>
    public static int ColumnHeight(int face, int i, int j) => Native.Api.ColumnHeight(face, i, j);

    public static LatticePos WorldToLattice(Double3 position)
    {
        WtLatticePos lp;
        Native.Api.WorldToLattice(&position, &lp);
        return new LatticePos(lp.Face, lp.U, lp.V, lp.K);
    }

    public static Double3 LatticeToWorld(int face, double u, double v, double k)
    {
        Double3 p;
        Native.Api.LatticeToWorld(face, u, v, k, &p);
        return p;
    }

    /// <summary>Planet-local position of a cell's centre.</summary>
    public static Double3 CellCenter(Cell c) => LatticeToWorld(c.Face, c.I + 0.5, c.J + 0.5, c.K + 0.5);

    public static Cell CellAt(Double3 position)
    {
        LatticePos lp = WorldToLattice(position);
        return new Cell(lp.Face, (int)Math.Floor(lp.U), (int)Math.Floor(lp.V), (int)Math.Floor(lp.K));
    }

    /// <summary>Casts a ray through the block lattice (computed in C++). Returns the first solid cell hit.</summary>
    public static bool Raycast(Double3 origin, Double3 direction, double maxDistance, out RayHit hit)
    {
        WtRayHit h;
        if (Native.Api.Raycast(&origin, &direction, maxDistance, &h) == 0)
        {
            hit = default;
            return false;
        }
        hit = new RayHit(FromWt(h.Hit), h.HasBefore != 0 ? FromWt(h.Before) : null);
        return true;
    }

    internal static WtCell ToWt(Cell c) => new() { Face = c.Face, I = c.I, J = c.J, K = c.K };
    internal static Cell FromWt(WtCell c) => new(c.Face, c.I, c.J, c.K);
}

/// <summary>The local player. Movement and collision are simulated in C++ from the input set each frame.</summary>
public static unsafe class Player
{
    public const double Radius = 0.3, Height = 1.8, EyeHeight = 1.6;

    public static PlayerState State
    {
        get
        {
            WtPlayerState s;
            Native.Api.GetPlayer(&s);
            return new PlayerState(s.Position, s.Velocity, s.Up, s.Forward, s.LookDir, s.Eye, s.Camera, s.Altitude,
                                   s.Flying != 0, s.ThirdPerson != 0, s.OnGround != 0, s.InWater != 0);
        }
    }

    public static bool Flying
    {
        get => State.Flying;
        set => Native.Api.SetFlying(value ? 1 : 0);
    }

    public static bool ThirdPerson
    {
        get => State.ThirdPerson;
        set => Native.Api.SetThirdPerson(value ? 1 : 0);
    }

    /// <summary>The view, as Minecraft's F5 cycles it: first person, from behind, from the front.</summary>
    public static CameraView Camera
    {
        get
        {
            WtPlayerState s;
            Native.Api.GetPlayer(&s);
            return (CameraView)s.ThirdPerson;
        }
        set => Native.Api.SetThirdPerson((int)value);
    }

    /// <summary>True while swimming: the player's body centre is inside a water block.</summary>
    public static bool InWater => State.InWater;

    /// <summary>Movement intent for this frame. Resets to neutral every frame, so set it each Update.</summary>
    public static void SetInput(in PlayerInput input)
    {
        var w = new WtPlayerInput
        {
            Forward = input.Forward ? 1 : 0,
            Back = input.Back ? 1 : 0,
            Left = input.Left ? 1 : 0,
            Right = input.Right ? 1 : 0,
            Jump = input.Jump ? 1 : 0,
            Down = input.Down ? 1 : 0,
            Sprint = input.Sprint ? 1 : 0,
            LookDx = input.LookDx,
            LookDy = input.LookDy,
        };
        Native.Api.SetPlayerInput(&w);
    }

    /// <summary>Whether a block in this cell would intersect the player's body.</summary>
    public static bool Overlaps(Cell c)
    {
        WtCell w = World.ToWt(c);
        return Native.Api.PlayerOverlapsCell(&w) != 0;
    }

    /// <summary>Raycast from the player's eye along the look direction.</summary>
    public static bool RaycastFromEye(double maxDistance, out RayHit hit)
    {
        PlayerState s = State;
        return World.Raycast(s.Eye, s.LookDir, maxDistance, out hit);
    }
}

/// <summary>Input for the current frame.</summary>
public static unsafe class Input
{
    internal static InputEvent* EventPtr;
    internal static int EventCount;

    /// <summary>This frame's key and mouse-button events, in order. Valid only during the frame.</summary>
    public static ReadOnlySpan<InputEvent> Events => new(EventPtr, EventCount);

    /// <summary>Mouse movement in pixels this frame (zero when the cursor is released).</summary>
    public static double MouseDx { get; internal set; }
    public static double MouseDy { get; internal set; }

    /// <summary>True while the game has captured the mouse (Escape releases it).</summary>
    public static bool MouseCaptured { get; internal set; }

    public static bool IsKeyDown(Key key) => Native.Api.IsKeyDown((int)key) != 0;
    public static bool IsMouseButtonDown(MouseButton button) => Native.Api.IsMouseButtonDown((int)button) != 0;
}

public static class Time
{
    /// <summary>Seconds since the previous frame.</summary>
    public static double Delta { get; internal set; }

    /// <summary>Seconds since the game started.</summary>
    public static double Now { get; internal set; }
}

/// <summary>On-screen HUD: the hotbar, and a status line (currently the window title).</summary>
public static unsafe class Hud
{
    public const int HotbarSlots = 9;

    /// <summary>Shows the hotbar: up to nine slots (<see cref="Block.Air"/> = empty) with one selected.</summary>
    public static void SetHotbar(ReadOnlySpan<Block> slots, int selected)
    {
        byte* ids = stackalloc byte[HotbarSlots];
        int n = Math.Min(slots.Length, HotbarSlots);
        for (int i = 0; i < n; i++) ids[i] = (byte)slots[i];
        Native.Api.SetHotbar(ids, n, selected);
    }

    /// <summary>The hotbar as last set. It lives in the engine, so it survives script reloads. False if never set.</summary>
    public static bool TryGetHotbar(Span<Block> slots, out int selected)
    {
        byte* ids = stackalloc byte[HotbarSlots];
        int sel;
        selected = 0;
        if (Native.Api.GetHotbar(ids, &sel) == 0) return false;  // never set: leave the caller's defaults
        for (int i = 0; i < Math.Min(slots.Length, HotbarSlots); i++) slots[i] = (Block)ids[i];
        selected = sel;
        return true;
    }

    /// <summary>Opens the creative item selection. While it is open the engine handles input itself and reports
    /// picks as <see cref="InputEventType.HotbarSet"/> events.</summary>
    public static void OpenItemSelection() => Native.Api.OpenScreen(1);

    private static string _status = "";

    public static string Status
    {
        get => _status;
        set
        {
            value ??= "";
            if (value == _status) return;  // only cross into C++ on change
            _status = value;
            Span<byte> bytes = stackalloc byte[512];
            int n = Encoding.UTF8.GetBytes(value.AsSpan(0, Math.Min(value.Length, 128)), bytes);
            fixed (byte* p = bytes) Native.Api.SetStatusText(p, n);
        }
    }
}

public static unsafe class Log
{
    public static void Info(string message) => Write(0, message);
    public static void Warn(string message) => Write(1, message);
    public static void Error(string message) => Write(2, message);

    internal static void Write(int level, string message)
    {
        byte[] bytes = Encoding.UTF8.GetBytes(message);
        fixed (byte* p = bytes) Native.Api.Log(level, p, bytes.Length);
    }
}
