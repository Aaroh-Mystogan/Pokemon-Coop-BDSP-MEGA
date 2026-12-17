using System;
using System.Linq;
using PKHeX.Core;

namespace PKLumiHex.Mac;

/// <summary>
/// Creates valid new Pokémon from scratch, Showdown sets, or legal Encounter Database templates.
/// </summary>
public static class PokemonFactory
{
    public static PKM CreateNew(SaveFile sav, ushort species = 25, byte form = 0, byte level = 50)
    {
        var pk = sav.BlankPKM;
        pk.Species = species;
        pk.Form = form;
        pk.Language = sav.Language > 0 ? sav.Language : (int)LanguageID.English;
        pk.Version = (int)sav.Version;
        pk.OT_Name = string.IsNullOrWhiteSpace(sav.OT) ? "Dawn" : sav.OT;
        pk.OT_Gender = sav.Gender;
        pk.TID16 = sav.TID16;
        pk.SID16 = sav.SID16;
        pk.EncryptionConstant = Util.Rand32();
        pk.PID = Util.Rand32();
        pk.Ball = (int)Ball.Poke;
        pk.CurrentLevel = Math.Clamp((int)level, 1, 100);
        pk.Met_Level = Math.Clamp((int)level, 1, 100);
        pk.MetDate = DateOnly.FromDateTime(DateTime.Today);
        pk.Met_Location = sav is SAV8BS ? 356 : 0; // Route 201 in BDSP
        pk.OT_Friendship = pk.PersonalInfo.BaseFriendship;
        pk.Gender = pk.GetSaneGender();
        pk.Nature = (int)Nature.Hardy;
        pk.StatNature = pk.Nature;
        pk.ClearNickname();
        pk.RefreshAbility(0);

        // Populate legal/level-up moves so the Pokémon is immediately battle-ready
        var moves = new ushort[4];
        pk.GetMoveSet(moves, random: false);
        if (moves[0] == 0)
            moves[0] = 33; // Tackle fallback
        pk.SetMoves(moves);
        pk.SetRelearnMoves(moves);
        pk.HealPP();

        pk.IV_HP = 31;
        pk.IV_ATK = 31;
        pk.IV_DEF = 31;
        pk.IV_SPA = 31;
        pk.IV_SPD = 31;
        pk.IV_SPE = 31;

        pk.ResetPartyStats();
        pk.RefreshChecksum();
        return pk;
    }

    public static PKM? TryGenerateLegalEncounter(SaveFile sav, ushort species, byte form = 0)
    {
        var template = CreateNew(sav, species, form, 50);
        try
        {
            var encounters = EncounterMovesetGenerator.GenerateEncounters(template, sav, Array.Empty<ushort>(), GameVersion.BD, GameVersion.SP);
            var enc = encounters.FirstOrDefault();
            if (enc is null)
                return null;

            var generated = enc.ConvertToPKM(sav);
            if (generated.GetType() != sav.PKMType)
            {
                var converted = EntityConverter.ConvertToType(generated, sav.PKMType, out _);
                if (converted is not null)
                    generated = converted;
            }
            generated.ResetPartyStats();
            generated.RefreshChecksum();
            return generated;
        }
        catch
        {
            return null;
        }
    }

    public static PKM CreateFromShowdown(SaveFile sav, string showdownText)
    {
        var set = new ShowdownSet(showdownText);
        if (set.Species == 0)
            throw new InvalidOperationException("Could not parse a valid Pokémon species from the Showdown text.");

        var pk = CreateNew(sav, set.Species, set.Form, (byte)Math.Clamp(set.Level, 1, 100));
        pk.ApplySetDetails(set);
        pk.HealPP();
        pk.ResetPartyStats();
        pk.RefreshChecksum();
        return pk;
    }

    public static string ExportShowdown(PKM pk)
    {
        return ShowdownParsing.GetShowdownText(pk);
    }

    public static void SuggestLegalMoves(PKM pk)
    {
        var moves = new ushort[4];
        pk.GetMoveSet(moves, random: false);
        if (moves[0] != 0)
        {
            pk.SetMoves(moves);
            pk.HealPP();
        }
    }
}
