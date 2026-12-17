using System;
using System.Buffers.Binary;
using System.Collections.Generic;
using System.Linq;
using System.Reflection;
using PKHeX.Core;

namespace PKLumiHex.Mac;

/// <summary>
/// Custom Mega Evolution &amp; Primal Orb item definitions plus raw BDSP MyItem8b buffer helpers.
/// </summary>
public static class ItemCatalog
{
    public const int RedOrb = 534;
    public const int BlueOrb = 535;
    public const int AbsoliteZ = 622;
    public const int CharizarditeX = 660;
    public const int Absolite = 677;
    public const int CharizarditeY = 678;
    public const int MegaRing = 696;
    public const int MegaBracelet = 744;
    public const int KeyStone = 773;

    // Exact 1-to-1 mirror of kAllMegaStones (92 stones) in src/mega/main.cpp.
    public static readonly Dictionary<int, string> MegaStoneNames = new()
    {
        // Gen VI: Pokémon X & Y (30)
        [656] = "Gengarite",
        [657] = "Gardevoirite",
        [658] = "Ampharosite",
        [659] = "Venusaurite",
        [660] = "Charizardite X",
        [661] = "Blastoisinite",
        [662] = "Mewtwonite X",
        [663] = "Mewtwonite Y",
        [664] = "Blazikenite",
        [665] = "Medichamite",
        [666] = "Houndoominite",
        [667] = "Aggronite",
        [668] = "Banettite",
        [669] = "Tyranitarite",
        [670] = "Scizorite",
        [671] = "Pinsirite",
        [672] = "Aerodactylite",
        [673] = "Lucarionite",
        [674] = "Abomasite",
        [675] = "Kangaskhanite",
        [676] = "Gyaradosite",
        [677] = "Absolite",
        [678] = "Charizardite Y",
        [679] = "Alakazite",
        [680] = "Heracronite",
        [681] = "Mawilite",
        [682] = "Manectite",
        [683] = "Garchompite",
        [684] = "Latiasite",
        [685] = "Latiosite",
        // Gen VI: Pokémon Omega Ruby & Alpha Sapphire (17)
        [752] = "Swampertite",
        [753] = "Sceptilite",
        [754] = "Sablenite",
        [755] = "Altarianite",
        [756] = "Galladite",
        [757] = "Audinite",
        [758] = "Metagrossite",
        [759] = "Sharpedonite",
        [760] = "Slowbronite",
        [761] = "Steelixite",
        [762] = "Pidgeotite",
        [763] = "Glalitite",
        [764] = "Diancite",
        [767] = "Cameruptite",
        [768] = "Lopunnite",
        [769] = "Salamencite",
        [770] = "Beedrillite",
        // Gen IX: Pokémon Legends: Z-A & Mega Dimension DLC (45)
        [837]  = "Clefablite",
        [838]  = "Victreebelite",
        [839]  = "Starminite",
        [840]  = "Dragoninite",
        [848]  = "Meganiumite",
        [859]  = "Feraligite",
        [867]  = "Skarmorite",
        [868]  = "Froslassite",
        [869]  = "Heatranite",
        [870]  = "Darkranite",
        [871]  = "Emboarite",
        [897]  = "Excadrite",
        [898]  = "Scolipite",
        [899]  = "Scraftinite",
        [1058] = "Eelektrossite",
        [1059] = "Chandelurite",
        [1060] = "Chesnaughtite",
        [1061] = "Delphoxite",
        [1062] = "Greninjite",
        [1063] = "Pyroarite",
        [1064] = "Floettite",
        [1065] = "Malamarite",
        [1066] = "Barbaracite",
        [1067] = "Dragalgite",
        [1068] = "Hawluchanite",
        [1069] = "Zygardite",
        [1070] = "Drampanite",
        [1071] = "Zeraorite",
        [1072] = "Falinksite",
        [1073] = "Raichunite X",
        [1078] = "Raichunite Y",
        [1079] = "Chimechite",
        [622]  = "Absolite Z",
        [1082] = "Staraptite",
        [1083] = "Garchompite Z",
        [1101] = "Lucarionite Z",
        [1102] = "Golurkite",
        [1268] = "Meowsticite",
        [1272] = "Crabominite",
        [1273] = "Golisopite",
        [1274] = "Magearnite",
        [1275] = "Scovillainite",
        [1276] = "Baxcalibrite",
        [1277] = "Tatsugirinite",
        [426]  = "Glimmoranite",
    };

    public static readonly Dictionary<int, string> CustomItemNames = BuildCustomItemNames();

    private static Dictionary<int, string> BuildCustomItemNames()
    {
        var map = new Dictionary<int, string>(MegaStoneNames)
        {
            [RedOrb] = "Red Orb",
            [BlueOrb] = "Blue Orb",
            [MegaRing] = "Mega Ring",
            [MegaBracelet] = "Mega Bracelet",
            [KeyStone] = "Key Stone",
        };
        return map;
    }

    public static List<string> BuildChoiceList(IReadOnlyList<string> source)
    {
        var list = new List<string>(source.Count);
        for (int i = 0; i < source.Count; i++)
        {
            var name = string.IsNullOrWhiteSpace(source[i]) ? $"#{i}" : source[i];
            list.Add($"{name} ({i})");
        }
        return list;
    }

    public static List<string> BuildItemChoiceList(IReadOnlyList<string> source)
    {
        int maxId = Math.Max(source.Count - 1, CustomItemNames.Keys.Max());
        var list = new List<string>(maxId + 1);
        for (int i = 0; i <= maxId; i++)
        {
            string name;
            if (CustomItemNames.TryGetValue(i, out var custom))
                name = custom;
            else if (i < source.Count && !string.IsNullOrWhiteSpace(source[i]))
                name = source[i];
            else
                name = $"#{i}";
            list.Add($"{name} ({i})");
        }
        return list;
    }

    public static string FormatChoice(IReadOnlyList<string> source, int id)
    {
        if (id >= 0 && id < source.Count && !string.IsNullOrWhiteSpace(source[id]))
            return $"{source[id]} ({id})";
        return $"#{id} ({id})";
    }

    public static string FormatItemChoice(int id)
    {
        if (CustomItemNames.TryGetValue(id, out var custom))
            return $"{custom} ({id})";
        return FormatChoice(GameInfo.Strings.Item, id);
    }

    public static string GetSpeciesName(ushort species)
    {
        var names = GameInfo.Strings.Species;
        return species < names.Count ? names[species] : $"Species #{species}";
    }

    public static string GetItemName(int item)
    {
        if (CustomItemNames.TryGetValue(item, out var custom))
            return custom;
        var names = GameInfo.Strings.Item;
        return item >= 0 && item < names.Count && !string.IsNullOrWhiteSpace(names[item])
            ? names[item]
            : $"Item #{item}";
    }

    public static string GetMoveName(ushort move)
    {
        var names = GameInfo.Strings.Move;
        return move < names.Count && !string.IsNullOrWhiteSpace(names[move]) ? names[move] : $"Move #{move}";
    }

    public static string GetNatureName(int nature)
    {
        var names = GameInfo.Strings.Natures;
        return nature >= 0 && nature < names.Count ? names[nature] : $"Nature #{nature}";
    }

    public static bool TryParseChoiceId(string? text, IReadOnlyList<string> source, out int id)
    {
        id = 0;
        if (string.IsNullOrWhiteSpace(text))
            return false;

        var trimmed = text.Trim();
        if (int.TryParse(trimmed, out id))
            return true;

        int open = trimmed.LastIndexOf('(');
        int close = trimmed.LastIndexOf(')');
        if (open >= 0 && close > open + 1 && int.TryParse(trimmed.Substring(open + 1, close - open - 1), out id))
            return true;

        if (ReferenceEquals(source, GameInfo.Strings.Item))
        {
            foreach (var kv in CustomItemNames)
            {
                if (string.Equals(kv.Value, trimmed, StringComparison.OrdinalIgnoreCase))
                {
                    id = kv.Key;
                    return true;
                }
            }
        }

        for (int i = 0; i < source.Count; i++)
        {
            if (string.Equals(source[i], trimmed, StringComparison.OrdinalIgnoreCase))
            {
                id = i;
                return true;
            }
        }
        return false;
    }

    private const int BdspItemSize = 0xC;

    private static bool TryGetBdspItemBuffer(SAV8BS sav, out Memory<byte> buffer, out int baseOffset)
    {
        buffer = default;
        baseOffset = 0;

        object itemsBlock = sav.Items;
        const BindingFlags flags = BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic;
        var type = itemsBlock.GetType();

        for (var t = type; t is not null; t = t.BaseType)
        {
            if (t.GetProperty("Raw", flags)?.GetValue(itemsBlock) is Memory<byte> rawProp && rawProp.Length >= BdspItemSize)
            {
                buffer = rawProp;
                baseOffset = 0;
                return true;
            }
            if (t.GetField("Raw", flags)?.GetValue(itemsBlock) is Memory<byte> rawField && rawField.Length >= BdspItemSize)
            {
                buffer = rawField;
                baseOffset = 0;
                return true;
            }
        }

        byte[]? dataArr = null;
        int offset = 0;
        for (var t = type; t is not null; t = t.BaseType)
        {
            if (dataArr is null)
            {
                if (t.GetProperty("Data", flags)?.GetValue(itemsBlock) is byte[] dp)
                    dataArr = dp;
                else if (t.GetField("Data", flags)?.GetValue(itemsBlock) is byte[] df)
                    dataArr = df;
            }
            if (offset == 0)
            {
                if (t.GetProperty("Offset", flags)?.GetValue(itemsBlock) is int op && op > 0)
                    offset = op;
                else if (t.GetField("Offset", flags)?.GetValue(itemsBlock) is int of && of > 0)
                    offset = of;
            }
        }

        if (dataArr is not null && offset >= 0 && offset + BdspItemSize <= dataArr.Length)
        {
            buffer = dataArr;
            baseOffset = offset;
            return true;
        }

        return false;
    }

    private static bool TryGetBdspItemLayout(SAV8BS sav, out Memory<byte> buffer, out int baseOffset, out int stride, out int indexBase)
    {
        stride = BdspItemSize;
        indexBase = 1;
        if (!TryGetBdspItemBuffer(sav, out buffer, out baseOffset))
            return false;

        var samples = new List<(int Id, int Count)>();
        foreach (var pouch in sav.Inventory)
        {
            foreach (var item in pouch.Items)
            {
                if (item.Index > 0 && item.Count > 0)
                {
                    samples.Add((item.Index, item.Count));
                    if (samples.Count >= 12)
                        break;
                }
            }
            if (samples.Count >= 12)
                break;
        }

        if (samples.Count == 0)
            return true;

        var candidates = new (int Stride, int Base)[] { (12, 1), (12, 0), (16, 1), (16, 0) };
        int bestScore = -1;
        foreach (var cand in candidates)
        {
            int score = 0;
            foreach (var (id, cnt) in samples)
            {
                int slotIdx = id - cand.Base;
                if (slotIdx < 0)
                    continue;
                int pos = baseOffset + (slotIdx * cand.Stride);
                if (pos >= 0 && pos + 4 <= buffer.Length &&
                    BinaryPrimitives.ReadInt32LittleEndian(buffer.Span.Slice(pos, 4)) == cnt)
                {
                    score++;
                }
            }
            if (score > bestScore)
            {
                bestScore = score;
                stride = cand.Stride;
                indexBase = cand.Base;
            }
        }

        return true;
    }

    public static int GetBdspItemCount(SAV8BS sav, int itemId)
    {
        if (itemId <= 0 || !TryGetBdspItemLayout(sav, out var buffer, out var baseOffset, out var stride, out var indexBase))
            return 0;
        int slotIdx = itemId - indexBase;
        if (slotIdx < 0)
            return 0;
        int pos = baseOffset + (slotIdx * stride);
        if (pos < 0 || pos + stride > buffer.Length)
            return 0;
        return BinaryPrimitives.ReadInt32LittleEndian(buffer.Span.Slice(pos, 4));
    }

    public static bool SetBdspItemCount(SAV8BS sav, int itemId, int count)
    {
        if (itemId <= 0 || !TryGetBdspItemLayout(sav, out var buffer, out var baseOffset, out var stride, out var indexBase))
            return false;
        int slotIdx = itemId - indexBase;
        if (slotIdx < 0)
            return false;
        int pos = baseOffset + (slotIdx * stride);
        if (pos < 0 || pos + stride > buffer.Length)
            return false;
        int clamped = Math.Clamp(count, 0, 999);
        var slot = buffer.Span.Slice(pos, stride);
        BinaryPrimitives.WriteInt32LittleEndian(slot, clamped);
        if (clamped == 0)
        {
            slot.Slice(4).Clear();
        }
        else
        {
            slot[4] = 1; // VanishNew = true
            if (stride >= 12 && BinaryPrimitives.ReadUInt16LittleEndian(slot.Slice(10, 2)) == 0)
                BinaryPrimitives.WriteUInt16LittleEndian(slot.Slice(10, 2), (ushort)Math.Clamp(itemId, 1, ushort.MaxValue));
        }
        return true;
    }

    public static bool UpsertItemInPouch(InventoryPouch pouch, int itemId, int count)
    {
        int clamped = Math.Clamp(count, 0, Math.Max(1, pouch.MaxCount));
        var existing = pouch.Items.FirstOrDefault(i => i.Index == itemId);
        if (existing is not null)
        {
            existing.Count = clamped;
            if (clamped == 0)
                existing.Index = 0;
            return true;
        }

        if (clamped == 0)
            return true;

        var empty = pouch.Items.FirstOrDefault(i => i.Index == 0 || i.Count == 0);
        if (empty is null)
            return false;

        empty.Index = itemId;
        empty.Count = clamped;
        return true;
    }
}
