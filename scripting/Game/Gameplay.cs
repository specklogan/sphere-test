using WorldThing;

namespace Game;

/// <summary>
/// Core player controls: movement bindings, fly toggle, the F5 camera views, the hotbar and item selection (E),
/// and block editing.
/// Edit this file while the game runs and rebuild Game to hot-reload it:
///     dotnet build scripting/Game -o build/scripts
/// </summary>
public sealed class Gameplay : GameScript
{
    private const double Reach = 6.0;  // block edit distance

    // A new world's hotbar.
    private static readonly Block[] DefaultHotbar =
        [Block.Stone, Block.Dirt, Block.Grass, Block.Sand, Block.Snow, Block.Planks, Block.Torch, Block.OakLog, Block.OakLeaves];

    // Nine slots, as on screen. Air is an empty slot. The engine keeps a copy, restored after a hot reload and saved
    // with the world.
    private readonly Block[] Hotbar = (Block[])DefaultHotbar.Clone();

    private int _slot;

    private Block Selected => Hotbar[_slot];

    public override void Start() => LoadHotbar();

    // The engine's copy of the hotbar: restored after a hot reload, and a saved world's when one is entered. A new
    // world has none yet, and starts with the defaults.
    private void LoadHotbar()
    {
        if (Hud.TryGetHotbar(Hotbar, out int selected))
        {
            _slot = Math.Clamp(selected, 0, Hotbar.Length - 1);
        }
        else
        {
            DefaultHotbar.CopyTo(Hotbar, 0);
            _slot = 0;
        }
        ShowSelection();
    }

    public override void OnEvent(in InputEvent e)
    {
        if (e.IsWorldLoaded)
        {
            LoadHotbar();
            return;
        }
        if (!e.IsPress) return;

        if (e.IsHotbarSet)  // a pick in the item selection screen
        {
            _slot = Math.Clamp(e.HotbarSlot, 0, Hotbar.Length - 1);
            if (e.HotbarBlock != Block.Air) Hotbar[_slot] = e.HotbarBlock;
            ShowSelection();
            return;
        }

        switch (e.Key)
        {
            case Key.E: Hud.OpenItemSelection(); return;
            case Key.F: Player.Flying = !Player.Flying; return;
            case Key.F5 or Key.V:  // first person -> from behind -> from the front -> first person
                Player.Camera = (CameraView)(((int)Player.Camera + 1) % 3);
                return;
            case >= Key.D1 and <= Key.D9:
                _slot = e.Key - Key.D1;
                ShowSelection();
                return;
        }

        if (e.Scroll != 0)
        {
            // Wheel down moves right, wheel up left, wrapping round the bar.
            _slot = ((_slot - e.Scroll) % Hotbar.Length + Hotbar.Length) % Hotbar.Length;
            ShowSelection();
            return;
        }

        if (!Input.MouseCaptured) return;
        if (e.Button == MouseButton.Left) BreakBlock();
        else if (e.Button == MouseButton.Right) PlaceBlock();
    }

    public override void Update(double dt)
    {
        if (!Input.MouseCaptured) return;  // cursor released: leave the player's input neutral

        Player.SetInput(new PlayerInput
        {
            Forward = Input.IsKeyDown(Key.W),
            Back = Input.IsKeyDown(Key.S),
            Left = Input.IsKeyDown(Key.A),
            Right = Input.IsKeyDown(Key.D),
            Jump = Input.IsKeyDown(Key.Space),
            Down = Input.IsKeyDown(Key.LeftControl),
            Sprint = Input.IsKeyDown(Key.LeftShift),
            LookDx = Input.MouseDx,
            LookDy = Input.MouseDy,
        });
    }

    private static void BreakBlock()
    {
        if (!Player.RaycastFromEye(Reach, out RayHit hit)) return;
        Block broken = World.GetBlock(hit.Hit);
        // Water doesn't flow, so a block broken next to it fills with water instead of leaving an air pocket.
        World.SetBlock(hit.Hit, broken.IsWaterlogged() || TouchesWater(hit.Hit) ? Block.Water : Block.Air);
        RemoveOtherHalf(hit.Hit, broken);
        RemoveUnsupported(hit.Hit.Above);
    }

    // A two-block plant goes as a whole.
    private static void RemoveOtherHalf(Cell c, Block b)
    {
        if (b.IsTallPlantLower() && World.GetBlock(c.Above).IsTallPlantUpper()) World.SetBlock(c.Above, Block.Air);
        if (b.IsTallPlantUpper() && World.GetBlock(c.Below).IsTallPlantLower()) World.SetBlock(c.Below, Block.Air);
    }

    // Torches and plants standing on a cell that was just emptied lose their support, a whole kelp stalk at once.
    private static void RemoveUnsupported(Cell c)
    {
        for (Block b = World.GetBlock(c); b == Block.Torch || b.IsPlant(); b = World.GetBlock(c))
        {
            World.SetBlock(c, b.Emptied());
            c = c.Above;
        }
    }

    // Water above or beside the cell (not below: water never flows up into a hole).
    private static bool TouchesWater(Cell c) =>
        World.GetBlock(c.Above).IsWater() ||
        World.GetBlock(c with { I = c.I + 1 }).IsWater() ||
        World.GetBlock(c with { I = c.I - 1 }).IsWater() ||
        World.GetBlock(c with { J = c.J + 1 }).IsWater() ||
        World.GetBlock(c with { J = c.J - 1 }).IsWater();

    private void PlaceBlock()
    {
        Block block = Selected;
        if (block == Block.Air) return;  // empty slot
        if (!Player.RaycastFromEye(Reach, out RayHit hit)) return;
        // Plants give way: a block placed on one replaces it, as in Minecraft.
        Cell target;
        if (World.GetBlock(hit.Hit).IsPlant()) target = hit.Hit;
        else if (hit.Before is Cell before) target = before;
        else return;
        Block existing = World.GetBlock(target);

        if (block.IsWaterlogged())
        {
            // Sea plants stand in water, on something solid.
            if (existing != Block.Water || !World.GetBlock(target.Below).IsSolid()) return;
        }
        else if (block == Block.Torch || block.IsPlant())
        {
            // Torches and plants stand on the floor: an open (dry) cell with something solid under it.
            if ((existing != Block.Air && !existing.IsPlant()) || existing.IsWater() ||
                !World.GetBlock(target.Below).IsSolid()) return;
        }
        else if (block == Block.Water || block == Block.Lava)
        {
            // Liquids (static: they do not flow) fill an open cell, even one the player stands in.
            if (existing != Block.Air && !existing.IsPlant() && !existing.IsWater()) return;
        }
        else if (Player.Overlaps(target))
        {
            return;
        }

        // A two-block plant needs the cell above it free too.
        Block upper = UpperHalf(block);
        if (upper != Block.Air)
        {
            Block above = World.GetBlock(target.Above);
            if (above != Block.Air && !(above.IsPlant() && !above.IsTallPlantUpper())) return;
        }

        RemoveOtherHalf(target, existing);
        World.SetBlock(target, block);
        if (upper != Block.Air) World.SetBlock(target.Above, upper);
    }

    private static Block UpperHalf(Block b) => b switch
    {
        Block.TallGrassLower => Block.TallGrassUpper,
        Block.SunflowerLower => Block.SunflowerUpper,
        Block.ReedsLower => Block.ReedsUpper,
        _ => Block.Air,
    };

    private void ShowSelection()
    {
        Hud.SetHotbar(Hotbar, _slot);
        Hud.Status = Selected == Block.Air ? "[empty]" : $"[{Selected.ToString().ToLowerInvariant()}]";
    }
}
