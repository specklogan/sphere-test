namespace WorldThing;

/// <summary>
/// Base class for gameplay scripts. Every non-abstract subclass in Game.dll is created when the
/// scripts load (and again after each hot reload) and receives these calls on the main thread.
/// Engine state (blocks, player) lives in C++ and survives reloads; fields on a script do not.
/// </summary>
public abstract class GameScript
{
    /// <summary>Called once after the scripts load.</summary>
    public virtual void Start() { }

    /// <summary>Called for each key/mouse-button event this frame, before <see cref="Update"/>.</summary>
    public virtual void OnEvent(in InputEvent e) { }

    /// <summary>Called once per frame, before the engine simulates physics and renders.</summary>
    public virtual void Update(double dt) { }

    /// <summary>Called before the scripts are unloaded (hot reload or shutdown).</summary>
    public virtual void Stop() { }
}
