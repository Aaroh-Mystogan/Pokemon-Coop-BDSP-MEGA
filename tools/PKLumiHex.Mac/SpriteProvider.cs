using System.Collections.Concurrent;
using Avalonia.Media.Imaging;
using PKHeX.Core;

namespace PKLumiHex.Mac;

/// <summary>
/// Loads and caches native Avalonia Bitmaps directly from the bundled PKHeX PNG sprite assets.
/// Avoids Windows-only System.Drawing / libgdiplus dependencies on macOS.
/// </summary>
public static class SpriteProvider
{
    private static readonly string SpriteRoot = ResolveSpriteRoot();
    private static readonly ConcurrentDictionary<string, Bitmap?> Cache = new(StringComparer.OrdinalIgnoreCase);

    private static string ResolveSpriteRoot()
    {
        var baseDir = AppContext.BaseDirectory;
        var bundled = Path.Combine(baseDir, "Sprites");
        if (Directory.Exists(bundled))
            return bundled;

        var resources = Path.GetFullPath(Path.Combine(baseDir, "..", "Resources", "Sprites"));
        if (Directory.Exists(resources))
            return resources;

        return bundled;
    }

    private static Bitmap? LoadCached(string relativePath)
    {
        return Cache.GetOrAdd(relativePath, rel =>
        {
            var fullPath = Path.Combine(SpriteRoot, rel);
            if (!File.Exists(fullPath))
                return null;
            try
            {
                using var fs = File.OpenRead(fullPath);
                return new Bitmap(fs);
            }
            catch
            {
                return null;
            }
        });
    }

    public static Bitmap? GetPokemonSprite(PKM? pk)
    {
        if (pk is null || pk.Species == 0)
            return null;
        return GetPokemonSprite(pk.Species, pk.Form, pk.IsShiny, pk.IsEgg);
    }

    public static Bitmap? GetPokemonSprite(ushort species, byte form, bool isShiny, bool isEgg)
    {
        if (species == 0)
            return null;
        if (isEgg)
            return LoadCached(Path.Combine("poke", "b_egg.png"));

        if (isShiny)
        {
            if (form > 0)
            {
                var sf = LoadCached(Path.Combine("shiny", $"b_{species}-{form}s.png"));
                if (sf is not null) return sf;
            }
            var s = LoadCached(Path.Combine("shiny", $"b_{species}s.png"));
            if (s is not null) return s;
        }

        if (form > 0)
        {
            var nf = LoadCached(Path.Combine("poke", $"b_{species}-{form}.png"));
            if (nf is not null) return nf;
        }

        return LoadCached(Path.Combine("poke", $"b_{species}.png"))
            ?? LoadCached(Path.Combine("poke", "b_0.png"));
    }

    public static Bitmap? GetItemSprite(int itemId)
    {
        if (itemId <= 0)
            return null;
        return LoadCached(Path.Combine("items", $"bitem_{itemId}.png"))
            ?? LoadCached(Path.Combine("overlays", "helditem.png"));
    }

    public static Bitmap? GetBallSprite(int ballId)
    {
        if (ballId <= 0)
            ballId = 4; // Poké Ball
        return LoadCached(Path.Combine("ball", $"_ball{ballId}.png"))
            ?? LoadCached(Path.Combine("ball", "_ball4.png"));
    }

    public static Bitmap? GetShinyOverlay() => LoadCached(Path.Combine("overlays", "rare_icon_2.png"));
    public static Bitmap? GetHeldItemOverlay() => LoadCached(Path.Combine("overlays", "helditem.png"));
    public static Bitmap? GetValidIcon() => LoadCached(Path.Combine("ui", "valid.png"));
    public static Bitmap? GetWarnIcon() => LoadCached(Path.Combine("ui", "warn.png"));
    public static Bitmap? GetHintIcon() => LoadCached(Path.Combine("ui", "hint.png"));
}
