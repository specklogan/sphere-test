using System.Diagnostics;
using System.Reflection;
using System.Runtime.Loader;

namespace WorldThing;

/// <summary>
/// Loads Game.dll into a collectible load context and hot-reloads it when the file changes.
/// The new build is loaded and instantiated before the old one is dropped, so a broken build
/// leaves the running scripts in place.
/// </summary>
internal sealed class ScriptLoader : IDisposable
{
    private const string GameAssembly = "Game.dll";
    private static readonly TimeSpan Debounce = TimeSpan.FromMilliseconds(300);
    private const int MaxRetries = 5;

    private readonly string _gamePath;
    private readonly FileSystemWatcher _watcher;
    private long _changedAt;  // Stopwatch timestamp of the last change to Game.dll; 0 = none pending
    private int _retries;
    private int _generation;

    private GameLoadContext? _context;
    private GameScript[] _scripts = [];
    private bool[] _faulted = [];

    public ScriptLoader(string directory)
    {
        _gamePath = Path.Combine(directory, GameAssembly);

        _watcher = new FileSystemWatcher(directory, GameAssembly)
        {
            NotifyFilter = NotifyFilters.LastWrite | NotifyFilters.Size | NotifyFilters.FileName | NotifyFilters.CreationTime,
        };
        // Raised on a watcher thread: just record the time, the reload happens on the main thread.
        FileSystemEventHandler onChange = (_, _) => Interlocked.Exchange(ref _changedAt, Stopwatch.GetTimestamp());
        _watcher.Changed += onChange;
        _watcher.Created += onChange;
        _watcher.Renamed += (s, e) => onChange(s, e);
        _watcher.EnableRaisingEvents = true;

        Reload();
    }

    public void Update(double dt)
    {
        long changedAt = Volatile.Read(ref _changedAt);
        if (changedAt != 0 && Stopwatch.GetElapsedTime(changedAt) >= Debounce &&
            Interlocked.CompareExchange(ref _changedAt, 0, changedAt) == changedAt)
        {
            Reload();
        }

        ReadOnlySpan<InputEvent> events = Input.Events;
        for (int s = 0; s < _scripts.Length; s++)
        {
            if (_faulted[s]) continue;
            GameScript script = _scripts[s];
            try
            {
                for (int e = 0; e < events.Length; e++) script.OnEvent(in events[e]);
                script.Update(dt);
            }
            catch (Exception ex)
            {
                Fault(s, "Update", ex);
            }
        }
    }

    private void Reload()
    {
        if (!File.Exists(_gamePath))
        {
            Log.Error($"{_gamePath} not found; no gameplay scripts are running.");
            return;
        }

        GameLoadContext? context = null;
        GameScript[] scripts;
        try
        {
            context = new GameLoadContext(_gamePath);
            Assembly assembly = context.LoadFromBytes(_gamePath);
            scripts = assembly.GetTypes()
                .Where(t => t.IsClass && !t.IsAbstract && typeof(GameScript).IsAssignableFrom(t))
                .OrderBy(t => t.FullName, StringComparer.Ordinal)
                .Select(t => (GameScript)Activator.CreateInstance(t)!)
                .ToArray();
        }
        catch (Exception ex) when (ex is BadImageFormatException or IOException && _retries < MaxRetries)
        {
            // Most likely the build is still writing the file: try again shortly.
            context?.Unload();
            _retries++;
            Interlocked.Exchange(ref _changedAt, Stopwatch.GetTimestamp());
            return;
        }
        catch (Exception ex)
        {
            context?.Unload();
            _retries = 0;
            Log.Error($"Failed to load {GameAssembly}; keeping the previous scripts.\n{Unwrap(ex)}");
            return;
        }
        _retries = 0;

        UnloadCurrent();

        _context = context;
        _scripts = scripts;
        _faulted = new bool[scripts.Length];
        _generation++;
        Hud.Status = "";

        for (int s = 0; s < _scripts.Length; s++)
        {
            try { _scripts[s].Start(); }
            catch (Exception ex) { Fault(s, "Start", ex); }
        }

        string names = string.Join(", ", _scripts.Select(s => s.GetType().Name));
        Log.Info(_generation == 1
            ? $"Loaded {_scripts.Length} script(s): {names}"
            : $"Hot-reloaded {_scripts.Length} script(s) (#{_generation}): {names}");
    }

    private void UnloadCurrent()
    {
        for (int s = 0; s < _scripts.Length; s++)
        {
            if (_faulted[s]) continue;
            try { _scripts[s].Stop(); }
            catch (Exception ex) { Log.Error($"{_scripts[s].GetType().Name}.Stop threw: {ex}"); }
        }
        _scripts = [];
        _faulted = [];
        _context?.Unload();  // collected once nothing references its types any more
        _context = null;
    }

    private void Fault(int index, string phase, Exception ex)
    {
        _faulted[index] = true;
        Log.Error($"{_scripts[index].GetType().Name}.{phase} threw; the script is disabled until the next reload.\n{ex}");
    }

    private static Exception Unwrap(Exception ex) => ex is ReflectionTypeLoadException r && r.LoaderExceptions.Length > 0
        ? r.LoaderExceptions[0]!
        : ex;

    public void Dispose()
    {
        _watcher.Dispose();
        UnloadCurrent();
    }

    private sealed class GameLoadContext(string mainPath) : AssemblyLoadContext("Game", isCollectible: true)
    {
        private static readonly Assembly EngineAssembly = typeof(GameScript).Assembly;
        private readonly AssemblyDependencyResolver _resolver = new(mainPath);

        protected override Assembly? Load(AssemblyName name)
        {
            // The engine assembly lives in the host's own load context; hand out that instance so GameScript
            // and the API types are shared, never loaded a second time.
            if (name.Name == EngineAssembly.GetName().Name) return EngineAssembly;
            string? path = _resolver.ResolveAssemblyToPath(name);
            return path != null ? LoadFromBytes(path) : null;  // null: framework assemblies from the default context
        }

        protected override IntPtr LoadUnmanagedDll(string unmanagedDllName)
        {
            string? path = _resolver.ResolveUnmanagedDllToPath(unmanagedDllName);
            return path != null ? LoadUnmanagedDllFromPath(path) : IntPtr.Zero;
        }

        // Loads from memory so the file is never locked or mapped, and a rebuild can overwrite it freely.
        public Assembly LoadFromBytes(string path)
        {
            using var image = new MemoryStream(File.ReadAllBytes(path));
            string pdbPath = Path.ChangeExtension(path, ".pdb");
            using MemoryStream? symbols = File.Exists(pdbPath) ? new MemoryStream(File.ReadAllBytes(pdbPath)) : null;
            return LoadFromStream(image, symbols);
        }
    }
}
