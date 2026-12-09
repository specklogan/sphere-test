using System.Runtime.InteropServices;
using System.Text;
using WorldThing.Interop;

namespace WorldThing;

/// <summary>
/// Entry points called by the C++ engine (src/ScriptHost.cpp). Exceptions must never cross back into
/// native code (that would terminate the process), so every entry point catches everything.
/// </summary>
internal static unsafe class Host
{
    private static ScriptLoader? _loader;

    [UnmanagedCallersOnly]
    public static int Initialize(WtNativeApi* api, WtManagedCallbacks* callbacks, byte* scriptDir)
    {
        try
        {
            if (!Native.CheckLayout(api, out string error))
            {
                RawLog(api, error + " (rebuild the scripts)");
                return 1;
            }
            Native.Api = *api;

            callbacks->Version = AbiVersion.Value;
            callbacks->StructSize = (uint)sizeof(WtManagedCallbacks);
            callbacks->Update = &Update;
            callbacks->Shutdown = &Shutdown;

            string directory = Marshal.PtrToStringUTF8((IntPtr)scriptDir) ?? ".";
            Log.Info($".NET {Environment.Version} ({RuntimeInformation.FrameworkDescription}), scripts in {directory}");
            _loader = new ScriptLoader(directory);
            return 0;
        }
        catch (Exception ex)
        {
            RawLog(api, "Engine initialisation failed: " + ex);
            return 2;
        }
    }

    [UnmanagedCallersOnly]
    private static void Update(WtFrameInfo* frame)
    {
        try
        {
            Time.Delta = frame->Dt;
            Time.Now = frame->Time;
            Input.MouseDx = frame->MouseDx;
            Input.MouseDy = frame->MouseDy;
            Input.MouseCaptured = frame->MouseCaptured != 0;
            Input.EventPtr = frame->Events;
            Input.EventCount = frame->EventCount;

            _loader?.Update(frame->Dt);
        }
        catch (Exception ex)
        {
            Log.Error("Unhandled exception in script update: " + ex);
        }
        finally
        {
            // The event array belongs to the engine and is only valid during this call.
            Input.EventPtr = null;
            Input.EventCount = 0;
        }
    }

    [UnmanagedCallersOnly]
    private static void Shutdown()
    {
        try
        {
            _loader?.Dispose();
            _loader = null;
        }
        catch (Exception ex)
        {
            Log.Error("Exception during script shutdown: " + ex);
        }
    }

    private static void RawLog(WtNativeApi* api, string message)
    {
        try
        {
            byte[] bytes = Encoding.UTF8.GetBytes(message);
            fixed (byte* p = bytes) api->Log(2, p, bytes.Length);
        }
        catch
        {
            // Nothing else can be done without a working log.
        }
    }
}
