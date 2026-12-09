// Mirrors of the C ABI in src/ScriptApi.h. Field order, sizes and padding must match exactly;
// Host.Initialize checks the version and table sizes at startup.

using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;

namespace WorldThing.Interop;

internal static class AbiVersion
{
    public const uint Value = 6;  // kScriptApiVersion
}

[StructLayout(LayoutKind.Sequential)]
internal struct WtCell
{
    public int Face, I, J, K;
}

[StructLayout(LayoutKind.Sequential)]
internal struct WtRayHit
{
    public WtCell Hit;
    public WtCell Before;
    public int HasBefore;
    public int Pad;
}

[StructLayout(LayoutKind.Sequential)]
internal struct WtLatticePos
{
    public int Face;
    public int Pad;
    public double U, V, K;
}

[StructLayout(LayoutKind.Sequential)]
internal struct WtPlayerState
{
    public Double3 Position, Velocity, Up, Forward, LookDir, Eye, Camera;
    public double Altitude;
    public int Flying, ThirdPerson, OnGround, InWater;
}

[StructLayout(LayoutKind.Sequential)]
internal struct WtPlayerInput
{
    public int Forward, Back, Left, Right, Jump, Down, Sprint, Pad;
    public double LookDx, LookDy;
}

[StructLayout(LayoutKind.Sequential)]
internal unsafe struct WtFrameInfo
{
    public double Dt;
    public double Time;
    public double MouseDx, MouseDy;
    public InputEvent* Events;
    public int EventCount;
    public int MouseCaptured;
}

[StructLayout(LayoutKind.Sequential)]
internal struct WtBlockEdit
{
    public WtCell Cell;
    public byte Block;
    public byte Pad0, Pad1, Pad2;
}

// Function pointers called from C#. SuppressGCTransition is used only for calls that are trivial and
// never block (no locks, no I/O); anything touching the terrain edit lock keeps the normal transition.
[StructLayout(LayoutKind.Sequential)]
internal unsafe struct WtNativeApi
{
    public uint Version, StructSize, BlockCount, Reserved;

    public delegate* unmanaged<int, byte*, int, void> Log;

    public delegate* unmanaged<int, int, int, int, byte> GetBlock;
    public delegate* unmanaged<int, int, int, int, byte, void> SetBlock;
    public delegate* unmanaged<WtBlockEdit*, int, void> SetBlocks;
    public delegate* unmanaged<int, int, int, int> ColumnHeight;
    public delegate* unmanaged[SuppressGCTransition]<Double3*, WtLatticePos*, void> WorldToLattice;
    public delegate* unmanaged[SuppressGCTransition]<int, double, double, double, Double3*, void> LatticeToWorld;

    public delegate* unmanaged<Double3*, Double3*, double, WtRayHit*, int> Raycast;

    public delegate* unmanaged[SuppressGCTransition]<WtPlayerState*, void> GetPlayer;
    public delegate* unmanaged[SuppressGCTransition]<WtPlayerInput*, void> SetPlayerInput;
    public delegate* unmanaged[SuppressGCTransition]<int, void> SetFlying;
    public delegate* unmanaged[SuppressGCTransition]<int, void> SetThirdPerson;
    public delegate* unmanaged[SuppressGCTransition]<WtCell*, int> PlayerOverlapsCell;

    public delegate* unmanaged[SuppressGCTransition]<int, int> IsKeyDown;
    public delegate* unmanaged[SuppressGCTransition]<int, int> IsMouseButtonDown;

    public delegate* unmanaged<byte*, int, void> SetStatusText;
    public delegate* unmanaged[SuppressGCTransition]<byte*, int, int, void> SetHotbar;
    public delegate* unmanaged[SuppressGCTransition]<byte*, int*, int> GetHotbar;
    public delegate* unmanaged[SuppressGCTransition]<int, void> OpenScreen;
}

[StructLayout(LayoutKind.Sequential)]
internal unsafe struct WtManagedCallbacks
{
    public uint Version, StructSize;
    public delegate* unmanaged<WtFrameInfo*, void> Update;
    public delegate* unmanaged<void> Shutdown;
}

internal static class Native
{
    // A copy of the engine's table, set once in Host.Initialize.
    internal static WtNativeApi Api;

    internal static unsafe bool CheckLayout(WtNativeApi* api, out string error)
    {
        error = "";
        if (api->Version != AbiVersion.Value)
            error = $"API version mismatch: engine {api->Version}, scripts {AbiVersion.Value}";
        else if (api->StructSize != (uint)sizeof(WtNativeApi))
            error = $"NativeApi size mismatch: engine {api->StructSize}, scripts {sizeof(WtNativeApi)}";
        else if (api->BlockCount != (uint)Block.Count)
            error = $"Block enum mismatch: engine has {api->BlockCount} blocks, scripts {(int)Block.Count}";
        else if (sizeof(WtPlayerState) != 7 * 24 + 8 + 16 || sizeof(WtFrameInfo) != 48 || sizeof(WtBlockEdit) != 20 ||
                 sizeof(WtRayHit) != 40 || sizeof(WtLatticePos) != 32 || sizeof(WtPlayerInput) != 48 ||
                 Unsafe.SizeOf<InputEvent>() != 16)
            error = "Interop struct layout mismatch";
        return error.Length == 0;
    }
}
