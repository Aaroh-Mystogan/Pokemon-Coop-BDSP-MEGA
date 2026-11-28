using System.Globalization;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Input;
using Avalonia.Interactivity;
using Avalonia.Platform.Storage;
using Avalonia.Styling;
using PKHeX.Core;

namespace PKLumiHex.Mac;

public partial class MainWindow : Window
{
    private SaveFile? _sav;
    private string? _savePath;
    private PKM? _editorPkm;
    private SlotAddress _selectedSlot = new(IsParty: true, Box: 0, Slot: 0);
    private int _currentBox;
    private bool _suppressUiEvents;

    private readonly SlotTile[] _boxTiles = new SlotTile[30];
    private readonly SlotTile[] _partyTiles = new SlotTile[6];

    private List<string> _speciesChoices = new();
    private List<string> _itemChoices = new();
    private List<string> _moveChoices = new();
    private List<string> _abilityChoices = new();

    private static readonly (int Id, string Name)[] Languages =
    {
        (1, "Japanese (1)"), (2, "English (2)"), (3, "French (3)"), (4, "Italian (4)"),
        (5, "German (5)"), (7, "Spanish (7)"), (8, "Korean (8)"),
        (9, "Chinese Simplified (9)"), (10, "Chinese Traditional (10)")
    };

    private static readonly GameVersion[] OriginGames =
    {
        GameVersion.BD, GameVersion.SP, GameVersion.PLA, GameVersion.SW, GameVersion.SH,
        GameVersion.SL, GameVersion.VL, GameVersion.Pt, GameVersion.D, GameVersion.P,
        GameVersion.HG, GameVersion.SS, GameVersion.OR, GameVersion.AS, GameVersion.US, GameVersion.UM
    };

    private static readonly (int Id, string Name)[] Balls =
    {
        (1, "Master Ball"), (2, "Ultra Ball"), (3, "Great Ball"), (4, "Poké Ball"),
        (5, "Safari Ball"), (6, "Net Ball"), (7, "Dive Ball"), (8, "Nest Ball"),
        (9, "Repeat Ball"), (10, "Timer Ball"), (11, "Luxury Ball"), (12, "Premier Ball"),
        (13, "Dusk Ball"), (14, "Heal Ball"), (15, "Quick Ball"), (16, "Cherish Ball"),
        (17, "Fast Ball"), (18, "Level Ball"), (19, "Lure Ball"), (20, "Heavy Ball"),
        (21, "Love Ball"), (22, "Friend Ball"), (23, "Moon Ball"), (24, "Sport Ball"),
        (25, "Dream Ball"), (26, "Beast Ball")
    };

    private static readonly string[] HiddenPowerTypes =
    {
        "Fighting", "Flying", "Poison", "Ground", "Rock", "Bug", "Ghost", "Steel",
        "Fire", "Water", "Grass", "Electric", "Psychic", "Ice", "Dragon", "Dark"
    };

    public MainWindow()
    {
        InitializeComponent();
        PopulateLookupLists();
        InitializeSlotGrids();
        SetupDragHoverBoxArrows();
        SetupEditorFileDrop();
    }

    private void PopulateLookupLists()
    {
        _speciesChoices = ItemCatalog.BuildChoiceList(GameInfo.Strings.Species);
        _itemChoices = ItemCatalog.BuildItemChoiceList(GameInfo.Strings.Item);
        _moveChoices = ItemCatalog.BuildChoiceList(GameInfo.Strings.Move);
        _abilityChoices = ItemCatalog.BuildChoiceList(GameInfo.Strings.Ability);

        SpeciesAutoBox.ItemsSource = _speciesChoices;
        HeldItemAutoBox.ItemsSource = _itemChoices;
        BagItemAutoBox.ItemsSource = _itemChoices;
        AbilityAutoBox.ItemsSource = _abilityChoices;

        Move1AutoBox.ItemsSource = _moveChoices;
        Move2AutoBox.ItemsSource = _moveChoices;
        Move3AutoBox.ItemsSource = _moveChoices;
        Move4AutoBox.ItemsSource = _moveChoices;
        Relearn1AutoBox.ItemsSource = _moveChoices;
        Relearn2AutoBox.ItemsSource = _moveChoices;
        Relearn3AutoBox.ItemsSource = _moveChoices;
        Relearn4AutoBox.ItemsSource = _moveChoices;

        var natures = GameInfo.Strings.Natures.ToList();
        NatureCombo.ItemsSource = natures;
        StatNatureCombo.ItemsSource = natures;
        LanguageCombo.ItemsSource = Languages.Select(l => l.Name).ToList();
        OriginGameCombo.ItemsSource = OriginGames.Select(v => v.ToString()).ToList();
        BallCombo.ItemsSource = Balls.Select(b => $"{b.Name} ({b.Id})").ToList();
    }

    private void InitializeSlotGrids()
    {
        BoxGrid.Children.Clear();
        for (int i = 0; i < 30; i++)
        {
            var tile = new SlotTile(new SlotAddress(IsParty: false, Box: 0, Slot: i));
            WireSlotTile(tile);
            _boxTiles[i] = tile;
            BoxGrid.Children.Add(tile);
        }

        PartyGrid.Children.Clear();
        for (int i = 0; i < 6; i++)
        {
            var tile = new SlotTile(new SlotAddress(IsParty: true, Box: 0, Slot: i));
            WireSlotTile(tile);
            _partyTiles[i] = tile;
            PartyGrid.Children.Add(tile);
        }
    }

    private void WireSlotTile(SlotTile tile)
    {
        tile.SlotClicked += OnTileClicked;
        tile.ViewRequested += OnTileViewRequested;
        tile.SetRequested += OnTileSetRequested;
        tile.DeleteRequested += OnTileDeleteRequested;
        tile.CloneRequested += OnTileCloneRequested;
        tile.MoveToOtherContainerRequested += OnTileMoveToOtherContainer;
        tile.ExportPb8Requested += OnTileExportPb8;
        tile.CopyShowdownRequested += OnTileCopyShowdown;
        tile.SlotDropped += OnTileSwapOrMove;
        tile.FileDropped += OnTileFileDropped;
    }

    private void SetupDragHoverBoxArrows()
    {
        DragDrop.SetAllowDrop(PrevBoxBtn, true);
        DragDrop.SetAllowDrop(NextBoxBtn, true);

        DateTime lastSwitch = DateTime.MinValue;
        PrevBoxBtn.AddHandler(DragDrop.DragOverEvent, (_, e) =>
        {
            if (e.Data.Contains(SlotTile.DragFormat) && (DateTime.UtcNow - lastSwitch).TotalMilliseconds > 550)
            {
                lastSwitch = DateTime.UtcNow;
                SwitchBoxBy(-1);
            }
            e.DragEffects = DragDropEffects.Move;
            e.Handled = true;
        });

        NextBoxBtn.AddHandler(DragDrop.DragOverEvent, (_, e) =>
        {
            if (e.Data.Contains(SlotTile.DragFormat) && (DateTime.UtcNow - lastSwitch).TotalMilliseconds > 550)
            {
                lastSwitch = DateTime.UtcNow;
                SwitchBoxBy(+1);
            }
            e.DragEffects = DragDropEffects.Move;
            e.Handled = true;
        });
    }

    private void SetupEditorFileDrop()
    {
        DragDrop.SetAllowDrop(EditorDropZone, true);
        EditorDropZone.AddHandler(DragDrop.DragOverEvent, (_, e) =>
        {
            e.DragEffects = e.Data.Contains(DataFormats.Files) ? DragDropEffects.Copy : DragDropEffects.None;
            e.Handled = true;
        });
        EditorDropZone.AddHandler(DragDrop.DropEvent, (_, e) =>
        {
            if (_sav is null || !e.Data.Contains(DataFormats.Files))
                return;
            var path = e.Data.GetFiles()?.FirstOrDefault()?.Path.LocalPath;
            if (!string.IsNullOrEmpty(path))
                LoadPkmFileIntoEditor(path);
        });
    }

    // ==================== FILE OPEN / SAVE ====================

    private async void OnOpenClick(object? sender, RoutedEventArgs e)
    {
        var files = await StorageProvider.OpenFilePickerAsync(new FilePickerOpenOptions
        {
            Title = "Open Luminescent Platinum Save File",
            AllowMultiple = false
        });
        if (files.Count == 0)
            return;

        var path = files[0].TryGetLocalPath();
        if (string.IsNullOrEmpty(path))
            return;

        try
        {
            var data = await File.ReadAllBytesAsync(path);
            var sav = SaveUtil.GetVariantSAV(data);
            if (sav is null)
            {
                StatusText.Text = "Unrecognized save file format.";
                return;
            }

            _sav = sav;
            _savePath = path;
            EnableSaveMenus(true);
            LoadSaveIntoUi();
            StatusText.Text = $"Loaded {Path.GetFileName(path)} ({sav.Version}, Gen {sav.Generation})";
        }
        catch (Exception ex)
        {
            StatusText.Text = $"Open failed: {ex.Message}";
        }
    }

    private void EnableSaveMenus(bool enabled)
    {
        SaveButton.IsEnabled = enabled;
        SaveAsButton.IsEnabled = enabled;
        NewMonButton.IsEnabled = enabled;
        ShowdownBtn.IsEnabled = enabled;
        WorkspaceGrid.IsEnabled = enabled;

        MenuSave.IsEnabled = enabled;
        MenuSaveAs.IsEnabled = enabled;
        MenuLoadPb8.IsEnabled = enabled;
        MenuExportPb8.IsEnabled = enabled;
        MenuNewPokemon.IsEnabled = enabled;
        MenuLegalEncounter.IsEnabled = enabled;
        MenuShowdownImport.IsEnabled = enabled;
        MenuShowdownImportClip.IsEnabled = enabled;
        MenuShowdownExportClip.IsEnabled = enabled;
        MenuLegality.IsEnabled = enabled;
        MenuSortBox.IsEnabled = enabled;
        MenuHealParty.IsEnabled = enabled;
    }

    private async void OnSaveClick(object? sender, RoutedEventArgs e)
    {
        if (_sav is null || string.IsNullOrEmpty(_savePath))
            return;

        try
        {
            CompactPartyAndRefresh();
            var backupPath = $"{_savePath}.bak";
            if (File.Exists(_savePath))
                File.Copy(_savePath, backupPath, overwrite: true);

            var bytes = _sav.Write();
            await File.WriteAllBytesAsync(_savePath, bytes);
            StatusText.Text = $"Saved {Path.GetFileName(_savePath)} (+ {Path.GetFileName(backupPath)})";
        }
        catch (Exception ex)
        {
            StatusText.Text = $"Save failed: {ex.Message}";
        }
    }

    private async void OnSaveAsClick(object? sender, RoutedEventArgs e)
    {
        if (_sav is null)
            return;

        var file = await StorageProvider.SaveFilePickerAsync(new FilePickerSaveOptions
        {
            Title = "Save Luminescent Platinum Save File",
            SuggestedFileName = string.IsNullOrEmpty(_savePath) ? "SaveData.bin" : Path.GetFileName(_savePath)
        });
        var path = file?.TryGetLocalPath();
        if (string.IsNullOrEmpty(path))
            return;

        try
        {
            CompactPartyAndRefresh();
            var bytes = _sav.Write();
            await File.WriteAllBytesAsync(path, bytes);
            _savePath = path;
            StatusText.Text = $"Saved as {Path.GetFileName(path)}";
        }
        catch (Exception ex)
        {
            StatusText.Text = $"Save As failed: {ex.Message}";
        }
    }

    private void OnExitClick(object? sender, RoutedEventArgs e) => Close();

    private void OnToggleThemeClick(object? sender, RoutedEventArgs e)
    {
        if (Application.Current is null)
            return;
        Application.Current.RequestedThemeVariant =
            Application.Current.ActualThemeVariant == ThemeVariant.Dark
                ? ThemeVariant.Light
                : ThemeVariant.Dark;
    }

    // ==================== LOAD SAVE INTO UI ====================

    private void LoadSaveIntoUi()
    {
        if (_sav is null)
            return;

        _currentBox = 0;
        RefreshBoxPicker();

        var pockets = new List<string>();
        if (_sav is SAV8BS)
            pockets.Add("All Owned Items (BDSP Raw)");
        pockets.AddRange(_sav.Inventory.Select((p, idx) => $"{p.Type} ({idx})"));
        PocketPicker.ItemsSource = pockets;
        if (pockets.Count > 0)
            PocketPicker.SelectedIndex = 0;

        TrainerNameBox.Text = _sav.OT;
        TrainerGenderCombo.SelectedIndex = _sav.Gender == 1 ? 1 : 0;
        SavTidSpinner.Value = _sav.TID16;
        SavSidSpinner.Value = _sav.SID16;
        MoneySpinner.Value = _sav.Money;
        PlayedHoursSpinner.Value = _sav.PlayedHours;
        PlayedMinutesSpinner.Value = _sav.PlayedMinutes;
        PlayedSecondsSpinner.Value = _sav.PlayedSeconds;
        LanguageSpinner.Value = Math.Clamp(_sav.Language, 1, 10);
        VersionText.Text = $"Detected Save: {_sav.Version} (Gen {_sav.Generation}, {_sav.GetType().Name})";
        SaveSummaryBadge.Text = $"OT: {_sav.OT}  •  TID: {_sav.TID16:D5}  •  {_sav.Version}";

        RefreshAllGrids();

        // Load Party Slot 1 into the left editor immediately
        _selectedSlot = new SlotAddress(IsParty: true, Box: 0, Slot: 0);
        var firstMon = GetSlot(_selectedSlot);
        LoadPkmIntoEditor(firstMon.Species > 0 ? firstMon.Clone() : PokemonFactory.CreateNew(_sav, 25, 0, 50));
        RefreshAllGrids();
    }

    private void RefreshBoxPicker()
    {
        if (_sav is null)
            return;

        _suppressUiEvents = true;
        var names = new List<string>(_sav.BoxCount);
        for (int b = 0; b < _sav.BoxCount; b++)
        {
            int occupied = 0;
            for (int s = 0; s < _sav.BoxSlotCount; s++)
            {
                if (_sav.GetBoxSlotAtIndex(b, s).Species > 0)
                    occupied++;
            }
            var boxName = _sav.GetBoxName(b);
            if (string.IsNullOrWhiteSpace(boxName))
                boxName = $"Box {b + 1}";
            names.Add($"{b + 1:00}: {boxName} ({occupied}/30)");
        }
        BoxPicker.ItemsSource = names;
        BoxPicker.SelectedIndex = Math.Clamp(_currentBox, 0, _sav.BoxCount - 1);
        _suppressUiEvents = false;
    }

    private void RefreshAllGrids()
    {
        if (_sav is null)
            return;

        var search = BoxSearchBox.Text?.Trim() ?? string.Empty;

        for (int s = 0; s < 30; s++)
        {
            var addr = new SlotAddress(IsParty: false, Box: _currentBox, Slot: s);
            _boxTiles[s].Address = addr;
            var pk = s < _sav.BoxSlotCount ? _sav.GetBoxSlotAtIndex(_currentBox, s) : null;
            bool match = !string.IsNullOrEmpty(search) && pk is not null && pk.Species > 0 &&
                         ItemCatalog.GetSpeciesName(pk.Species).Contains(search, StringComparison.OrdinalIgnoreCase);
            _boxTiles[s].UpdateSlot(pk, _selectedSlot == addr, match);
        }

        int partyCount = 0;
        for (int s = 0; s < 6; s++)
        {
            var addr = new SlotAddress(IsParty: true, Box: 0, Slot: s);
            _partyTiles[s].Address = addr;
            var pk = _sav.GetPartySlotAtIndex(s);
            if (pk.Species > 0) partyCount++;
            bool match = !string.IsNullOrEmpty(search) && pk.Species > 0 &&
                         ItemCatalog.GetSpeciesName(pk.Species).Contains(search, StringComparison.OrdinalIgnoreCase);
            _partyTiles[s].UpdateSlot(pk, _selectedSlot == addr, match);
        }

        PartyHeaderText.Text = $"PARTY ({partyCount} / 6) — Drag & Drop freely between Box and Party";
        ActiveSlotText.Text = _selectedSlot.IsParty
            ? $"Selected: Party Slot {_selectedSlot.Slot + 1}"
            : $"Selected: Box {_selectedSlot.Box + 1}, Slot {_selectedSlot.Slot + 1}";
    }

    private PKM GetSlot(SlotAddress addr)
    {
        if (_sav is null)
            throw new InvalidOperationException("No save loaded.");
        return addr.IsParty
            ? _sav.GetPartySlotAtIndex(addr.Slot)
            : _sav.GetBoxSlotAtIndex(addr.Box, addr.Slot);
    }

    private void SetSlot(SlotAddress addr, PKM pk)
    {
        if (_sav is null)
            return;

        pk.ResetPartyStats();
        pk.RefreshChecksum();
        if (addr.IsParty)
        {
            _sav.SetPartySlotAtIndex(pk, addr.Slot);
            CompactPartyAndRefresh();
        }
        else
        {
            _sav.SetBoxSlotAtIndex(pk, addr.Box, addr.Slot);
        }
    }

    private void CompactPartyAndRefresh()
    {
        if (_sav is null)
            return;

        var party = new List<PKM>(6);
        for (int i = 0; i < 6; i++)
        {
            var p = _sav.GetPartySlotAtIndex(i);
            if (p.Species > 0)
            {
                p.ResetPartyStats();
                p.RefreshChecksum();
                party.Add(p);
            }
        }

        for (int i = 0; i < 6; i++)
        {
            var mon = i < party.Count ? party[i] : _sav.BlankPKM;
            _sav.SetPartySlotAtIndex(mon, i, PKMImportSetting.Skip, PKMImportSetting.Skip);
        }
    }

    // ==================== BOX NAVIGATION ====================

    private void SwitchBoxBy(int delta)
    {
        if (_sav is null)
            return;
        _currentBox = (_currentBox + delta + _sav.BoxCount) % _sav.BoxCount;
        RefreshBoxPicker();
        RefreshAllGrids();
    }

    private void OnPrevBoxClick(object? sender, RoutedEventArgs e) => SwitchBoxBy(-1);
    private void OnNextBoxClick(object? sender, RoutedEventArgs e) => SwitchBoxBy(+1);

    private void OnBoxChanged(object? sender, SelectionChangedEventArgs e)
    {
        if (_suppressUiEvents || _sav is null || BoxPicker.SelectedIndex < 0)
            return;
        _currentBox = BoxPicker.SelectedIndex;
        RefreshAllGrids();
    }

    private void OnBoxSearchChanged(object? sender, TextChangedEventArgs e) => RefreshAllGrids();

    // ==================== SLOT TILE EVENTS (VIEW / SET / DRAG / CONTEXT MENU) ====================

    private void OnTileClicked(SlotAddress addr)
    {
        if (_sav is null)
            return;
        _selectedSlot = addr;
        var pk = GetSlot(addr);
        if (pk.Species > 0)
            LoadPkmIntoEditor(pk.Clone());
        RefreshAllGrids();
    }

    private void OnTileViewRequested(SlotAddress addr)
    {
        if (_sav is null)
            return;
        _selectedSlot = addr;
        var pk = GetSlot(addr);
        LoadPkmIntoEditor(pk.Species > 0 ? pk.Clone() : PokemonFactory.CreateNew(_sav, 25, 0, 50));
        RefreshAllGrids();
    }

    private void OnTileSetRequested(SlotAddress addr)
    {
        if (_sav is null)
            return;
        var built = ReadEditorIntoPkm();
        if (built is null || built.Species == 0)
        {
            StatusText.Text = "Select a valid species in the left editor before setting a slot.";
            return;
        }
        _selectedSlot = addr;
        SetSlot(addr, built);
        RefreshBoxPicker();
        RefreshAllGrids();
        StatusText.Text = $"Set {ItemCatalog.GetSpeciesName(built.Species)} into {(addr.IsParty ? $"Party {addr.Slot + 1}" : $"Box {addr.Box + 1} Slot {addr.Slot + 1}")}.";
    }

    private void OnTileDeleteRequested(SlotAddress addr)
    {
        if (_sav is null)
            return;
        if (addr.IsParty && _sav.PartyCount <= 1 && GetSlot(addr).Species > 0)
        {
            StatusText.Text = "Cannot delete the last Pokémon in your Party.";
            return;
        }
        SetSlot(addr, _sav.BlankPKM);
        RefreshBoxPicker();
        RefreshAllGrids();
        StatusText.Text = $"Cleared {(addr.IsParty ? $"Party Slot {addr.Slot + 1}" : $"Box {addr.Box + 1} Slot {addr.Slot + 1}")}.";
    }

    private void OnTileCloneRequested(SlotAddress addr)
    {
        if (_sav is null)
            return;
        var src = GetSlot(addr);
        if (src.Species == 0)
            return;

        if (!TryFindFirstOpenBoxSlot(_currentBox, out var dest))
        {
            StatusText.Text = "No open Box slots available to clone into.";
            return;
        }

        var clone = src.Clone();
        clone.EncryptionConstant = Util.Rand32();
        SetSlot(dest, clone);
        _currentBox = dest.Box;
        RefreshBoxPicker();
        RefreshAllGrids();
        StatusText.Text = $"Cloned {ItemCatalog.GetSpeciesName(clone.Species)} to Box {dest.Box + 1}, Slot {dest.Slot + 1}.";
    }

    private void OnTileMoveToOtherContainer(SlotAddress addr)
    {
        if (_sav is null)
            return;
        var src = GetSlot(addr);
        if (src.Species == 0)
            return;

        if (addr.IsParty)
        {
            if (_sav.PartyCount <= 1)
            {
                StatusText.Text = "You must keep at least 1 Pokémon in your Party.";
                return;
            }
            if (!TryFindFirstOpenBoxSlot(_currentBox, out var boxDest))
            {
                StatusText.Text = "All boxes are full!";
                return;
            }
            SetSlot(boxDest, src.Clone());
            SetSlot(addr, _sav.BlankPKM);
            _currentBox = boxDest.Box;
            _selectedSlot = boxDest;
            RefreshBoxPicker();
            RefreshAllGrids();
            StatusText.Text = $"Moved {ItemCatalog.GetSpeciesName(src.Species)} to Box {boxDest.Box + 1}, Slot {boxDest.Slot + 1}.";
        }
        else
        {
            int openParty = -1;
            for (int i = 0; i < 6; i++)
            {
                if (_sav.GetPartySlotAtIndex(i).Species == 0)
                {
                    openParty = i;
                    break;
                }
            }
            if (openParty < 0)
            {
                StatusText.Text = "Party is full (6/6). Drag onto a Party slot to swap instead!";
                return;
            }
            var partyDest = new SlotAddress(IsParty: true, Box: 0, Slot: openParty);
            SetSlot(partyDest, src.Clone());
            SetSlot(addr, _sav.BlankPKM);
            _selectedSlot = partyDest;
            RefreshBoxPicker();
            RefreshAllGrids();
            StatusText.Text = $"Moved {ItemCatalog.GetSpeciesName(src.Species)} to Party Slot {openParty + 1}.";
        }
    }

    private void OnTileSwapOrMove(SlotAddress source, SlotAddress dest)
    {
        if (_sav is null || source == dest)
            return;

        var srcMon = GetSlot(source).Clone();
        var dstMon = GetSlot(dest).Clone();
        if (srcMon.Species == 0)
            return;

        // Prevent emptying the last remaining Party Pokémon into an empty Box slot
        if (source.IsParty && !dest.IsParty && dstMon.Species == 0 && _sav.PartyCount <= 1)
        {
            StatusText.Text = "Cannot leave Party empty — swap with a Box Pokémon instead.";
            return;
        }

        // Write destination first, then source (so Party never transiently becomes empty)
        if (dest.IsParty)
            _sav.SetPartySlotAtIndex(srcMon, dest.Slot);
        else
            _sav.SetBoxSlotAtIndex(srcMon, dest.Box, dest.Slot);

        if (source.IsParty)
            _sav.SetPartySlotAtIndex(dstMon, source.Slot);
        else
            _sav.SetBoxSlotAtIndex(dstMon, source.Box, source.Slot);

        CompactPartyAndRefresh();
        _selectedSlot = dest;
        LoadPkmIntoEditor(srcMon.Clone());
        RefreshBoxPicker();
        RefreshAllGrids();

        var action = dstMon.Species > 0 ? "Swapped" : "Moved";
        StatusText.Text = $"{action} {ItemCatalog.GetSpeciesName(srcMon.Species)} cleanly.";
    }

    private async void OnTileExportPb8(SlotAddress addr)
    {
        if (_sav is null)
            return;
        var pk = GetSlot(addr);
        if (pk.Species == 0)
            return;
        await ExportPkmToFileAsync(pk);
    }

    private async void OnTileCopyShowdown(SlotAddress addr)
    {
        if (_sav is null)
            return;
        var pk = GetSlot(addr);
        if (pk.Species == 0 || Clipboard is null)
            return;
        await Clipboard.SetTextAsync(PokemonFactory.ExportShowdown(pk));
        StatusText.Text = $"Copied Showdown set for {ItemCatalog.GetSpeciesName(pk.Species)} to clipboard.";
    }

    private void OnTileFileDropped(SlotAddress addr, string path)
    {
        if (_sav is null)
            return;
        var pk = TryLoadPkmFromFile(path);
        if (pk is null)
        {
            StatusText.Text = $"Could not load Pokémon file: {Path.GetFileName(path)}";
            return;
        }
        SetSlot(addr, pk);
        _selectedSlot = addr;
        LoadPkmIntoEditor(pk.Clone());
        RefreshBoxPicker();
        RefreshAllGrids();
        StatusText.Text = $"Imported {ItemCatalog.GetSpeciesName(pk.Species)} from {Path.GetFileName(path)}.";
    }

    private bool TryFindFirstOpenBoxSlot(int startBox, out SlotAddress addr)
    {
        addr = default;
        if (_sav is null)
            return false;

        for (int offset = 0; offset < _sav.BoxCount; offset++)
        {
            int b = (startBox + offset) % _sav.BoxCount;
            for (int s = 0; s < _sav.BoxSlotCount; s++)
            {
                if (_sav.GetBoxSlotAtIndex(b, s).Species == 0)
                {
                    addr = new SlotAddress(IsParty: false, Box: b, Slot: s);
                    return true;
                }
            }
        }
        return false;
    }

    // ==================== LEFT EDITOR: LOAD / READ / LIVE PREVIEW ====================

    private void LoadPkmIntoEditor(PKM pk)
    {
        _suppressUiEvents = true;
        _editorPkm = pk;

        PidBox.Text = $"{pk.PID:X8}";
        SpeciesAutoBox.Text = ItemCatalog.FormatChoice(GameInfo.Strings.Species, pk.Species);
        NicknameBox.Text = pk.Nickname;
        NicknamedCheck.IsChecked = pk.IsNicknamed;
        LevelSpinner.Value = Math.Clamp(pk.CurrentLevel, 1, 100);
        ExpSpinner.Value = pk.EXP;

        NatureCombo.SelectedIndex = Math.Clamp(pk.Nature, 0, Math.Max(0, GameInfo.Strings.Natures.Count - 1));
        StatNatureCombo.SelectedIndex = Math.Clamp(pk.StatNature, 0, Math.Max(0, GameInfo.Strings.Natures.Count - 1));
        HeldItemAutoBox.Text = ItemCatalog.FormatItemChoice(pk.HeldItem);
        AbilityAutoBox.Text = ItemCatalog.FormatChoice(GameInfo.Strings.Ability, pk.Ability);
        FormSpinner.Value = pk.Form;
        FriendshipSpinner.Value = pk.OT_Friendship;

        int langIdx = Array.FindIndex(Languages, l => l.Id == pk.Language);
        LanguageCombo.SelectedIndex = langIdx >= 0 ? langIdx : 1;
        IsEggCheck.IsChecked = pk.IsEgg;
        PkrsInfectedCheck.IsChecked = pk.PKRS_Infected;
        PkrsCuredCheck.IsChecked = pk.PKRS_Cured;

        // Met tab
        int gameIdx = Array.IndexOf(OriginGames, (GameVersion)pk.Version);
        OriginGameCombo.SelectedIndex = gameIdx >= 0 ? gameIdx : 0;
        int ballIdx = Array.FindIndex(Balls, b => b.Id == pk.Ball);
        BallCombo.SelectedIndex = ballIdx >= 0 ? ballIdx : 3;
        MetLocationSpinner.Value = pk.Met_Location;
        MetLevelSpinner.Value = pk.Met_Level;
        MetDateBox.Text = pk.MetDate?.ToString("yyyy-MM-dd", CultureInfo.InvariantCulture) ?? "";
        FatefulCheck.IsChecked = pk.FatefulEncounter;
        EggLocationSpinner.Value = pk.Egg_Location;
        EggDateBox.Text = pk.EggMetDate?.ToString("yyyy-MM-dd", CultureInfo.InvariantCulture) ?? "";

        // Stats tab
        IvHpSpinner.Value = pk.IV_HP;
        IvAtkSpinner.Value = pk.IV_ATK;
        IvDefSpinner.Value = pk.IV_DEF;
        IvSpaSpinner.Value = pk.IV_SPA;
        IvSpdSpinner.Value = pk.IV_SPD;
        IvSpeSpinner.Value = pk.IV_SPE;

        EvHpSpinner.Value = pk.EV_HP;
        EvAtkSpinner.Value = pk.EV_ATK;
        EvDefSpinner.Value = pk.EV_DEF;
        EvSpaSpinner.Value = pk.EV_SPA;
        EvSpdSpinner.Value = pk.EV_SPD;
        EvSpeSpinner.Value = pk.EV_SPE;

        if (pk is IHyperTrain ht)
        {
            HtHpCheck.IsChecked = ht.HT_HP;
            HtAtkCheck.IsChecked = ht.HT_ATK;
            HtDefCheck.IsChecked = ht.HT_DEF;
            HtSpaCheck.IsChecked = ht.HT_SPA;
            HtSpdCheck.IsChecked = ht.HT_SPD;
            HtSpeCheck.IsChecked = ht.HT_SPE;
        }
        else
        {
            HtHpCheck.IsChecked = HtAtkCheck.IsChecked = HtDefCheck.IsChecked =
                HtSpaCheck.IsChecked = HtSpdCheck.IsChecked = HtSpeCheck.IsChecked = false;
        }

        // Attacks tab
        Move1AutoBox.Text = ItemCatalog.FormatChoice(GameInfo.Strings.Move, pk.Move1);
        Move2AutoBox.Text = ItemCatalog.FormatChoice(GameInfo.Strings.Move, pk.Move2);
        Move3AutoBox.Text = ItemCatalog.FormatChoice(GameInfo.Strings.Move, pk.Move3);
        Move4AutoBox.Text = ItemCatalog.FormatChoice(GameInfo.Strings.Move, pk.Move4);
        PpUp1Spinner.Value = pk.Move1_PPUps;
        PpUp2Spinner.Value = pk.Move2_PPUps;
        PpUp3Spinner.Value = pk.Move3_PPUps;
        PpUp4Spinner.Value = pk.Move4_PPUps;

        Relearn1AutoBox.Text = ItemCatalog.FormatChoice(GameInfo.Strings.Move, pk.RelearnMove1);
        Relearn2AutoBox.Text = ItemCatalog.FormatChoice(GameInfo.Strings.Move, pk.RelearnMove2);
        Relearn3AutoBox.Text = ItemCatalog.FormatChoice(GameInfo.Strings.Move, pk.RelearnMove3);
        Relearn4AutoBox.Text = ItemCatalog.FormatChoice(GameInfo.Strings.Move, pk.RelearnMove4);

        // OT / Misc tab
        OtNameBox.Text = pk.OT_Name;
        OtGenderCombo.SelectedIndex = pk.OT_Gender == 1 ? 1 : 0;
        TidSpinner.Value = pk.TID16;
        SidSpinner.Value = pk.SID16;
        EcBox.Text = $"{pk.EncryptionConstant:X8}";
        HtNameBox.Text = pk.HT_Name;

        MarkCircle.IsChecked = pk.GetMarking(0) != 0;
        MarkTriangle.IsChecked = pk.GetMarking(1) != 0;
        MarkSquare.IsChecked = pk.GetMarking(2) != 0;
        MarkHeart.IsChecked = pk.GetMarking(3) != 0;
        MarkStar.IsChecked = pk.GetMarking(4) != 0;
        MarkDiamond.IsChecked = pk.GetMarking(5) != 0;

        _suppressUiEvents = false;
        RefreshEditorPreviewAndStats();
    }

    private PKM? ReadEditorIntoPkm()
    {
        if (_sav is null)
            return null;

        var pk = _editorPkm?.Clone() ?? PokemonFactory.CreateNew(_sav, 25, 0, 50);

        if (uint.TryParse(PidBox.Text?.Trim(), NumberStyles.HexNumber, CultureInfo.InvariantCulture, out var pid))
            pk.PID = pid;
        if (ItemCatalog.TryParseChoiceId(SpeciesAutoBox.Text, GameInfo.Strings.Species, out var species) && species > 0)
            pk.Species = (ushort)species;
        if (ItemCatalog.TryParseChoiceId(HeldItemAutoBox.Text, GameInfo.Strings.Item, out var heldItem) && heldItem >= 0)
            pk.HeldItem = heldItem;
        if (ItemCatalog.TryParseChoiceId(AbilityAutoBox.Text, GameInfo.Strings.Ability, out var ability) && ability >= 0)
            pk.Ability = ability;

        pk.Form = (byte)Math.Clamp((int)(FormSpinner.Value ?? 0), 0, 64);
        pk.CurrentLevel = Math.Clamp((int)(LevelSpinner.Value ?? 1), 1, 100);
        pk.OT_Friendship = Math.Clamp((int)(FriendshipSpinner.Value ?? 70), 0, 255);

        pk.IsNicknamed = NicknamedCheck.IsChecked == true;
        if (!string.IsNullOrWhiteSpace(NicknameBox.Text))
            pk.Nickname = NicknameBox.Text.Trim();
        else
            pk.ClearNickname();

        if (NatureCombo.SelectedIndex >= 0)
            pk.Nature = NatureCombo.SelectedIndex;
        if (StatNatureCombo.SelectedIndex >= 0)
            pk.StatNature = StatNatureCombo.SelectedIndex;

        if (LanguageCombo.SelectedIndex >= 0 && LanguageCombo.SelectedIndex < Languages.Length)
            pk.Language = Languages[LanguageCombo.SelectedIndex].Id;

        pk.IsEgg = IsEggCheck.IsChecked == true;
        pk.PKRS_Infected = PkrsInfectedCheck.IsChecked == true;
        pk.PKRS_Cured = PkrsCuredCheck.IsChecked == true;

        // Met
        if (OriginGameCombo.SelectedIndex >= 0 && OriginGameCombo.SelectedIndex < OriginGames.Length)
            pk.Version = (int)OriginGames[OriginGameCombo.SelectedIndex];
        if (BallCombo.SelectedIndex >= 0 && BallCombo.SelectedIndex < Balls.Length)
            pk.Ball = Balls[BallCombo.SelectedIndex].Id;
        pk.Met_Location = Math.Clamp((int)(MetLocationSpinner.Value ?? 0), 0, 65535);
        pk.Met_Level = Math.Clamp((int)(MetLevelSpinner.Value ?? 1), 0, 100);
        if (DateOnly.TryParseExact(MetDateBox.Text?.Trim(), "yyyy-MM-dd", CultureInfo.InvariantCulture, DateTimeStyles.None, out var metDate))
            pk.MetDate = metDate;
        pk.FatefulEncounter = FatefulCheck.IsChecked == true;
        pk.Egg_Location = Math.Clamp((int)(EggLocationSpinner.Value ?? 0), 0, 65535);
        if (DateOnly.TryParseExact(EggDateBox.Text?.Trim(), "yyyy-MM-dd", CultureInfo.InvariantCulture, DateTimeStyles.None, out var eggDate))
            pk.EggMetDate = eggDate;

        // Stats
        pk.IV_HP = Math.Clamp((int)(IvHpSpinner.Value ?? 0), 0, 31);
        pk.IV_ATK = Math.Clamp((int)(IvAtkSpinner.Value ?? 0), 0, 31);
        pk.IV_DEF = Math.Clamp((int)(IvDefSpinner.Value ?? 0), 0, 31);
        pk.IV_SPA = Math.Clamp((int)(IvSpaSpinner.Value ?? 0), 0, 31);
        pk.IV_SPD = Math.Clamp((int)(IvSpdSpinner.Value ?? 0), 0, 31);
        pk.IV_SPE = Math.Clamp((int)(IvSpeSpinner.Value ?? 0), 0, 31);

        pk.EV_HP = Math.Clamp((int)(EvHpSpinner.Value ?? 0), 0, 252);
        pk.EV_ATK = Math.Clamp((int)(EvAtkSpinner.Value ?? 0), 0, 252);
        pk.EV_DEF = Math.Clamp((int)(EvDefSpinner.Value ?? 0), 0, 252);
        pk.EV_SPA = Math.Clamp((int)(EvSpaSpinner.Value ?? 0), 0, 252);
        pk.EV_SPD = Math.Clamp((int)(EvSpdSpinner.Value ?? 0), 0, 252);
        pk.EV_SPE = Math.Clamp((int)(EvSpeSpinner.Value ?? 0), 0, 252);

        if (pk is IHyperTrain ht)
        {
            ht.HT_HP = HtHpCheck.IsChecked == true;
            ht.HT_ATK = HtAtkCheck.IsChecked == true;
            ht.HT_DEF = HtDefCheck.IsChecked == true;
            ht.HT_SPA = HtSpaCheck.IsChecked == true;
            ht.HT_SPD = HtSpdCheck.IsChecked == true;
            ht.HT_SPE = HtSpeCheck.IsChecked == true;
        }

        // Moves
        if (ItemCatalog.TryParseChoiceId(Move1AutoBox.Text, GameInfo.Strings.Move, out var m1) && m1 >= 0) pk.Move1 = (ushort)m1;
        if (ItemCatalog.TryParseChoiceId(Move2AutoBox.Text, GameInfo.Strings.Move, out var m2) && m2 >= 0) pk.Move2 = (ushort)m2;
        if (ItemCatalog.TryParseChoiceId(Move3AutoBox.Text, GameInfo.Strings.Move, out var m3) && m3 >= 0) pk.Move3 = (ushort)m3;
        if (ItemCatalog.TryParseChoiceId(Move4AutoBox.Text, GameInfo.Strings.Move, out var m4) && m4 >= 0) pk.Move4 = (ushort)m4;
        pk.Move1_PPUps = Math.Clamp((int)(PpUp1Spinner.Value ?? 0), 0, 3);
        pk.Move2_PPUps = Math.Clamp((int)(PpUp2Spinner.Value ?? 0), 0, 3);
        pk.Move3_PPUps = Math.Clamp((int)(PpUp3Spinner.Value ?? 0), 0, 3);
        pk.Move4_PPUps = Math.Clamp((int)(PpUp4Spinner.Value ?? 0), 0, 3);
        pk.HealPP();

        if (ItemCatalog.TryParseChoiceId(Relearn1AutoBox.Text, GameInfo.Strings.Move, out var r1) && r1 >= 0) pk.RelearnMove1 = (ushort)r1;
        if (ItemCatalog.TryParseChoiceId(Relearn2AutoBox.Text, GameInfo.Strings.Move, out var r2) && r2 >= 0) pk.RelearnMove2 = (ushort)r2;
        if (ItemCatalog.TryParseChoiceId(Relearn3AutoBox.Text, GameInfo.Strings.Move, out var r3) && r3 >= 0) pk.RelearnMove3 = (ushort)r3;
        if (ItemCatalog.TryParseChoiceId(Relearn4AutoBox.Text, GameInfo.Strings.Move, out var r4) && r4 >= 0) pk.RelearnMove4 = (ushort)r4;

        // OT / Misc
        if (!string.IsNullOrWhiteSpace(OtNameBox.Text))
            pk.OT_Name = OtNameBox.Text.Trim();
        pk.OT_Gender = OtGenderCombo.SelectedIndex == 1 ? 1 : 0;
        pk.TID16 = (ushort)Math.Clamp((int)(TidSpinner.Value ?? 0), 0, 65535);
        pk.SID16 = (ushort)Math.Clamp((int)(SidSpinner.Value ?? 0), 0, 65535);
        if (uint.TryParse(EcBox.Text?.Trim(), NumberStyles.HexNumber, CultureInfo.InvariantCulture, out var ec))
            pk.EncryptionConstant = ec;
        if (!string.IsNullOrWhiteSpace(HtNameBox.Text))
            pk.HT_Name = HtNameBox.Text.Trim();

        pk.SetMarking(0, MarkCircle.IsChecked == true ? 1 : 0);
        pk.SetMarking(1, MarkTriangle.IsChecked == true ? 1 : 0);
        pk.SetMarking(2, MarkSquare.IsChecked == true ? 1 : 0);
        pk.SetMarking(3, MarkHeart.IsChecked == true ? 1 : 0);
        pk.SetMarking(4, MarkStar.IsChecked == true ? 1 : 0);
        pk.SetMarking(5, MarkDiamond.IsChecked == true ? 1 : 0);

        pk.ResetPartyStats();
        pk.RefreshChecksum();
        _editorPkm = pk;
        return pk;
    }

    private void RefreshEditorPreviewAndStats()
    {
        if (_editorPkm is null)
            return;

        var pk = _editorPkm;
        EditorSpriteImage.Source = SpriteProvider.GetPokemonSprite(pk);
        EditorShinyOverlay.Source = SpriteProvider.GetShinyOverlay();
        EditorShinyOverlay.IsVisible = pk.IsShiny;

        if (pk.HeldItem > 0)
        {
            EditorHeldItemOverlay.Source = SpriteProvider.GetItemSprite(pk.HeldItem);
            EditorHeldItemOverlay.IsVisible = true;
        }
        else
        {
            EditorHeldItemOverlay.IsVisible = false;
        }
        EditorBallOverlay.Source = SpriteProvider.GetBallSprite(pk.Ball);

        EditorTitleText.Text = pk.Species > 0
            ? $"{ItemCatalog.GetSpeciesName(pk.Species)} (Lv.{pk.CurrentLevel})"
            : "Empty Pokémon";
        EditorSubtitleText.Text = pk.Species > 0
            ? $"Held: {(pk.HeldItem > 0 ? ItemCatalog.GetItemName(pk.HeldItem) : "None")}  •  {ItemCatalog.GetNatureName(pk.StatNature)}"
            : "Pick a species or click + New Pokémon";

        ShinyToggleBtn.Content = pk.IsShiny ? "★ Shiny: ON" : "☆ Shiny: Off";
        GenderToggleBtn.Content = pk.Gender switch
        {
            0 => "♂ Male",
            1 => "♀ Female",
            _ => "— Genderless"
        };

        // Live legality check
        try
        {
            var la = new LegalityAnalysis(pk);
            LegalityIcon.Source = la.Valid ? SpriteProvider.GetValidIcon() : SpriteProvider.GetWarnIcon();
            ToolTip.SetTip(LegalityButton, la.Valid ? "Legal! Click for full report." : "Flagged — click for full Legality Report.");
        }
        catch
        {
            LegalityIcon.Source = SpriteProvider.GetHintIcon();
        }

        // Base & Final stats
        var pi = pk.PersonalInfo;
        BaseHpText.Text = pi.HP.ToString();
        BaseAtkText.Text = pi.ATK.ToString();
        BaseDefText.Text = pi.DEF.ToString();
        BaseSpaText.Text = pi.SPA.ToString();
        BaseSpdText.Text = pi.SPD.ToString();
        BaseSpeText.Text = pi.SPE.ToString();

        pk.ResetPartyStats();
        FinalHpText.Text = pk.Stat_HPCurrent.ToString();
        FinalAtkText.Text = pk.Stat_ATK.ToString();
        FinalDefText.Text = pk.Stat_DEF.ToString();
        FinalSpaText.Text = pk.Stat_SPA.ToString();
        FinalSpdText.Text = pk.Stat_SPD.ToString();
        FinalSpeText.Text = pk.Stat_SPE.ToString();

        int evTotal = pk.EV_HP + pk.EV_ATK + pk.EV_DEF + pk.EV_SPA + pk.EV_SPD + pk.EV_SPE;
        EvTotalText.Text = $"EV Total: {evTotal} / 510";
        int hpIdx = Math.Clamp(pk.HPType, 0, HiddenPowerTypes.Length - 1);
        HiddenPowerText.Text = $"Hidden Power: {HiddenPowerTypes[hpIdx]}";
    }

    private void OnEditorIdentityChanged(object? sender, RoutedEventArgs e)
    {
        if (_suppressUiEvents || _editorPkm is null)
            return;
        ReadEditorIntoPkm();
        RefreshEditorPreviewAndStats();
    }

    private void OnLevelChanged(object? sender, NumericUpDownValueChangedEventArgs e)
    {
        if (_suppressUiEvents || _editorPkm is null)
            return;
        ReadEditorIntoPkm();
        _suppressUiEvents = true;
        ExpSpinner.Value = _editorPkm.EXP;
        _suppressUiEvents = false;
        RefreshEditorPreviewAndStats();
    }

    private void OnFormChanged(object? sender, NumericUpDownValueChangedEventArgs e)
    {
        if (_suppressUiEvents || _editorPkm is null)
            return;
        ReadEditorIntoPkm();
        RefreshEditorPreviewAndStats();
    }

    private void OnBallChanged(object? sender, SelectionChangedEventArgs e)
    {
        if (_suppressUiEvents || _editorPkm is null)
            return;
        ReadEditorIntoPkm();
        RefreshEditorPreviewAndStats();
    }

    private void OnEggCheckedChanged(object? sender, RoutedEventArgs e)
    {
        if (_suppressUiEvents || _editorPkm is null)
            return;
        ReadEditorIntoPkm();
        RefreshEditorPreviewAndStats();
    }

    private void OnStatsNumericChanged(object? sender, NumericUpDownValueChangedEventArgs e)
    {
        OnStatsInputChanged(sender, e);
    }

    private void OnStatsNatureChanged(object? sender, SelectionChangedEventArgs e)
    {
        OnStatsInputChanged(sender, e);
    }

    private void OnStatsInputChanged(object? sender, EventArgs e)
    {
        if (_suppressUiEvents || _editorPkm is null)
            return;
        ReadEditorIntoPkm();
        RefreshEditorPreviewAndStats();
    }

    private void OnStatsCheckChanged(object? sender, RoutedEventArgs e)
    {
        if (_suppressUiEvents || _editorPkm is null)
            return;
        ReadEditorIntoPkm();
        RefreshEditorPreviewAndStats();
    }

    private void OnShinyToggleClick(object? sender, RoutedEventArgs e)
    {
        if (_editorPkm is null)
            return;
        ReadEditorIntoPkm();
        _editorPkm.SetIsShiny(!_editorPkm.IsShiny);
        _suppressUiEvents = true;
        PidBox.Text = $"{_editorPkm.PID:X8}";
        _suppressUiEvents = false;
        RefreshEditorPreviewAndStats();
    }

    private void OnGenderToggleClick(object? sender, RoutedEventArgs e)
    {
        if (_editorPkm is null)
            return;
        ReadEditorIntoPkm();
        _editorPkm.Gender = (_editorPkm.Gender + 1) % 3;
        RefreshEditorPreviewAndStats();
    }

    private void OnRerollPidClick(object? sender, RoutedEventArgs e)
    {
        if (_editorPkm is null)
            return;
        _editorPkm.PID = Util.Rand32();
        PidBox.Text = $"{_editorPkm.PID:X8}";
        RefreshEditorPreviewAndStats();
    }

    private void OnRerollEcClick(object? sender, RoutedEventArgs e)
    {
        if (_editorPkm is null)
            return;
        _editorPkm.EncryptionConstant = Util.Rand32();
        EcBox.Text = $"{_editorPkm.EncryptionConstant:X8}";
    }

    // ==================== CREATE / APPLY / SHOWDOWN / ENCOUNTER ====================

    private void OnNewPokemonClick(object? sender, RoutedEventArgs e)
    {
        if (_sav is null)
            return;
        ushort species = 25;
        if (ItemCatalog.TryParseChoiceId(SpeciesAutoBox.Text, GameInfo.Strings.Species, out var parsed) && parsed > 0)
            species = (ushort)parsed;

        var fresh = PokemonFactory.CreateNew(_sav, species, 0, 50);
        LoadPkmIntoEditor(fresh);
        StatusText.Text = $"Created new {ItemCatalog.GetSpeciesName(species)} in editor — customize and click 'Set to Slot' or '+ Add to Box'.";
    }

    private void OnGenerateLegalClick(object? sender, RoutedEventArgs e)
    {
        if (_sav is null)
            return;
        ushort species = 25;
        if (ItemCatalog.TryParseChoiceId(SpeciesAutoBox.Text, GameInfo.Strings.Species, out var parsed) && parsed > 0)
            species = (ushort)parsed;
        byte form = (byte)Math.Clamp((int)(FormSpinner.Value ?? 0), 0, 64);

        var legal = PokemonFactory.TryGenerateLegalEncounter(_sav, species, form);
        if (legal is not null)
        {
            LoadPkmIntoEditor(legal);
            StatusText.Text = $"Generated legal encounter for {ItemCatalog.GetSpeciesName(species)}!";
        }
        else
        {
            var fallback = PokemonFactory.CreateNew(_sav, species, form, 50);
            LoadPkmIntoEditor(fallback);
            StatusText.Text = $"No native encounter found for {ItemCatalog.GetSpeciesName(species)} — created clean template instead.";
        }
    }

    private void OnApplyToSelectedSlotClick(object? sender, RoutedEventArgs e)
    {
        OnTileSetRequested(_selectedSlot);
    }

    private void OnAddEditorToFirstOpenBoxClick(object? sender, RoutedEventArgs e)
    {
        if (_sav is null)
            return;
        var built = ReadEditorIntoPkm();
        if (built is null || built.Species == 0)
            return;

        if (!TryFindFirstOpenBoxSlot(_currentBox, out var dest))
        {
            StatusText.Text = "No open Box slots available.";
            return;
        }
        SetSlot(dest, built);
        _currentBox = dest.Box;
        _selectedSlot = dest;
        RefreshBoxPicker();
        RefreshAllGrids();
        StatusText.Text = $"Added {ItemCatalog.GetSpeciesName(built.Species)} to Box {dest.Box + 1}, Slot {dest.Slot + 1}.";
    }

    private async void OnShowdownImportClick(object? sender, RoutedEventArgs e)
    {
        if (_sav is null)
            return;
        var dlg = new TextDialog("Import Showdown Set", "", isReadOnly: false, okLabel: "Import");
        var ok = await dlg.ShowDialog<bool>(this);
        if (!ok || string.IsNullOrWhiteSpace(dlg.ResultText))
            return;

        try
        {
            var pk = PokemonFactory.CreateFromShowdown(_sav, dlg.ResultText);
            LoadPkmIntoEditor(pk);
            StatusText.Text = $"Imported Showdown set for {ItemCatalog.GetSpeciesName(pk.Species)} — click 'Set to Slot' or '+ Add to Box'.";
        }
        catch (Exception ex)
        {
            StatusText.Text = $"Showdown import failed: {ex.Message}";
        }
    }

    private async void OnShowdownImportClipboardClick(object? sender, RoutedEventArgs e)
    {
        if (_sav is null || Clipboard is null)
            return;
        var text = await Clipboard.GetTextAsync();
        if (string.IsNullOrWhiteSpace(text))
        {
            StatusText.Text = "Clipboard is empty.";
            return;
        }
        try
        {
            var pk = PokemonFactory.CreateFromShowdown(_sav, text);
            LoadPkmIntoEditor(pk);
            StatusText.Text = $"Imported {ItemCatalog.GetSpeciesName(pk.Species)} from clipboard.";
        }
        catch (Exception ex)
        {
            StatusText.Text = $"Showdown import failed: {ex.Message}";
        }
    }

    private async void OnShowdownExportClipboardClick(object? sender, RoutedEventArgs e)
    {
        if (Clipboard is null)
            return;
        var pk = ReadEditorIntoPkm();
        if (pk is null || pk.Species == 0)
            return;
        await Clipboard.SetTextAsync(PokemonFactory.ExportShowdown(pk));
        StatusText.Text = $"Copied Showdown set for {ItemCatalog.GetSpeciesName(pk.Species)} to clipboard.";
    }

    private async void OnLegalityReportClick(object? sender, RoutedEventArgs e)
    {
        var pk = ReadEditorIntoPkm();
        if (pk is null || pk.Species == 0)
            return;
        var la = new LegalityAnalysis(pk);
        var dlg = new TextDialog($"Legality Report — {ItemCatalog.GetSpeciesName(pk.Species)}", la.Report(verbose: true), isReadOnly: true);
        await dlg.ShowDialog<bool>(this);
    }

    private async void OnLoadPb8Click(object? sender, RoutedEventArgs e)
    {
        if (_sav is null)
            return;
        var files = await StorageProvider.OpenFilePickerAsync(new FilePickerOpenOptions
        {
            Title = "Load Pokémon File (.pb8 / .pk8)",
            AllowMultiple = false
        });
        var path = files.FirstOrDefault()?.TryGetLocalPath();
        if (!string.IsNullOrEmpty(path))
            LoadPkmFileIntoEditor(path);
    }

    private void LoadPkmFileIntoEditor(string path)
    {
        var pk = TryLoadPkmFromFile(path);
        if (pk is null)
        {
            StatusText.Text = $"Unrecognized Pokémon file: {Path.GetFileName(path)}";
            return;
        }
        LoadPkmIntoEditor(pk);
        StatusText.Text = $"Loaded {ItemCatalog.GetSpeciesName(pk.Species)} from {Path.GetFileName(path)}.";
    }

    private PKM? TryLoadPkmFromFile(string path)
    {
        if (_sav is null || !File.Exists(path))
            return null;
        try
        {
            var data = File.ReadAllBytes(path);
            var pk = EntityFormat.GetFromBytes(data);
            if (pk is null)
                return null;
            if (pk.GetType() != _sav.PKMType)
                pk = EntityConverter.ConvertToType(pk, _sav.PKMType, out _) ?? pk;
            return pk;
        }
        catch
        {
            return null;
        }
    }

    private async void OnExportEditorPb8Click(object? sender, RoutedEventArgs e)
    {
        var pk = ReadEditorIntoPkm();
        if (pk is null || pk.Species == 0)
            return;
        await ExportPkmToFileAsync(pk);
    }

    private async Task ExportPkmToFileAsync(PKM pk)
    {
        var ext = pk.Extension;
        var file = await StorageProvider.SaveFilePickerAsync(new FilePickerSaveOptions
        {
            Title = "Export Pokémon File",
            SuggestedFileName = $"{pk.Species:000} - {ItemCatalog.GetSpeciesName(pk.Species)}.{ext}"
        });
        var path = file?.TryGetLocalPath();
        if (string.IsNullOrEmpty(path))
            return;
        await File.WriteAllBytesAsync(path, pk.DecryptedBoxData);
        StatusText.Text = $"Exported {Path.GetFileName(path)}.";
    }

    // ==================== QUICK STAT / MOVE / BOX UTILITIES ====================

    private void OnMaxIvsClick(object? sender, RoutedEventArgs e)
    {
        _suppressUiEvents = true;
        IvHpSpinner.Value = IvAtkSpinner.Value = IvDefSpinner.Value =
            IvSpaSpinner.Value = IvSpdSpinner.Value = IvSpeSpinner.Value = 31;
        _suppressUiEvents = false;
        OnStatsInputChanged(sender, e);
    }

    private void OnRandomIvsClick(object? sender, RoutedEventArgs e)
    {
        _suppressUiEvents = true;
        IvHpSpinner.Value = Random.Shared.Next(32);
        IvAtkSpinner.Value = Random.Shared.Next(32);
        IvDefSpinner.Value = Random.Shared.Next(32);
        IvSpaSpinner.Value = Random.Shared.Next(32);
        IvSpdSpinner.Value = Random.Shared.Next(32);
        IvSpeSpinner.Value = Random.Shared.Next(32);
        _suppressUiEvents = false;
        OnStatsInputChanged(sender, e);
    }

    private void OnEvPhysSweepClick(object? sender, RoutedEventArgs e)
    {
        _suppressUiEvents = true;
        EvHpSpinner.Value = 4; EvAtkSpinner.Value = 252; EvDefSpinner.Value = 0;
        EvSpaSpinner.Value = 0; EvSpdSpinner.Value = 0; EvSpeSpinner.Value = 252;
        _suppressUiEvents = false;
        OnStatsInputChanged(sender, e);
    }

    private void OnEvSpecSweepClick(object? sender, RoutedEventArgs e)
    {
        _suppressUiEvents = true;
        EvHpSpinner.Value = 4; EvAtkSpinner.Value = 0; EvDefSpinner.Value = 0;
        EvSpaSpinner.Value = 252; EvSpdSpinner.Value = 0; EvSpeSpinner.Value = 252;
        _suppressUiEvents = false;
        OnStatsInputChanged(sender, e);
    }

    private void OnClearEvsClick(object? sender, RoutedEventArgs e)
    {
        _suppressUiEvents = true;
        EvHpSpinner.Value = EvAtkSpinner.Value = EvDefSpinner.Value =
            EvSpaSpinner.Value = EvSpdSpinner.Value = EvSpeSpinner.Value = 0;
        _suppressUiEvents = false;
        OnStatsInputChanged(sender, e);
    }

    private void OnSuggestMovesClick(object? sender, RoutedEventArgs e)
    {
        var pk = ReadEditorIntoPkm();
        if (pk is null || pk.Species == 0)
            return;
        PokemonFactory.SuggestLegalMoves(pk);
        LoadPkmIntoEditor(pk);
        StatusText.Text = $"Suggested legal moves for {ItemCatalog.GetSpeciesName(pk.Species)}.";
    }

    private void OnMaxPpUpsClick(object? sender, RoutedEventArgs e)
    {
        PpUp1Spinner.Value = PpUp2Spinner.Value = PpUp3Spinner.Value = PpUp4Spinner.Value = 3;
    }

    private void OnSortBoxClick(object? sender, RoutedEventArgs e)
    {
        if (_sav is null)
            return;
        var mons = new List<PKM>();
        for (int s = 0; s < _sav.BoxSlotCount; s++)
        {
            var pk = _sav.GetBoxSlotAtIndex(_currentBox, s);
            if (pk.Species > 0)
                mons.Add(pk.Clone());
        }
        mons.Sort((a, b) =>
        {
            int cmp = a.Species.CompareTo(b.Species);
            return cmp != 0 ? cmp : a.Form.CompareTo(b.Form);
        });
        for (int s = 0; s < _sav.BoxSlotCount; s++)
        {
            var mon = s < mons.Count ? mons[s] : _sav.BlankPKM;
            _sav.SetBoxSlotAtIndex(mon, _currentBox, s);
        }
        RefreshBoxPicker();
        RefreshAllGrids();
        StatusText.Text = $"Sorted Box {_currentBox + 1} by National Dex #.";
    }

    private void OnHealPartyClick(object? sender, RoutedEventArgs e)
    {
        if (_sav is null)
            return;
        CompactPartyAndRefresh();
        RefreshAllGrids();
        StatusText.Text = "Healed all Party Pokémon and refreshed party stats & checksums.";
    }

    // ==================== BAG TAB ====================

    private void OnPocketChanged(object? sender, SelectionChangedEventArgs e) => RefreshBagList();
    private void OnBagFilterChanged(object? sender, TextChangedEventArgs e) => RefreshBagList();

    private void RefreshBagList()
    {
        if (_sav is null || PocketPicker.SelectedIndex < 0)
            return;

        var filter = BagFilterBox.Text?.Trim() ?? string.Empty;
        var rows = new List<string>();

        if (_sav is SAV8BS sav8bs && PocketPicker.SelectedIndex == 0)
        {
            int maxId = Math.Min(sav8bs.MaxItemID, GameInfo.Strings.Item.Count - 1);
            for (int id = 1; id <= maxId; id++)
            {
                int itemCount = ItemCatalog.GetBdspItemCount(sav8bs, id);
                if (itemCount <= 0)
                    continue;
                var label = $"{ItemCatalog.GetItemName(id)} ({id})  ×{itemCount}";
                if (string.IsNullOrEmpty(filter) || label.Contains(filter, StringComparison.OrdinalIgnoreCase))
                    rows.Add(label);
            }
            BagItemList.ItemsSource = rows;
            return;
        }

        int pouchIdx = _sav is SAV8BS ? PocketPicker.SelectedIndex - 1 : PocketPicker.SelectedIndex;
        if (pouchIdx < 0 || pouchIdx >= _sav.Inventory.Count)
            return;

        var pouch = _sav.Inventory[pouchIdx];
        foreach (var item in pouch.Items)
        {
            if (item.Index <= 0 || item.Count <= 0)
                continue;
            var label = $"{ItemCatalog.GetItemName(item.Index)} ({item.Index})  ×{item.Count}";
            if (string.IsNullOrEmpty(filter) || label.Contains(filter, StringComparison.OrdinalIgnoreCase))
                rows.Add(label);
        }
        BagItemList.ItemsSource = rows;
    }

    private void OnBagItemSelected(object? sender, SelectionChangedEventArgs e)
    {
        if (BagItemList.SelectedItem is not string text)
            return;

        int timesIdx = text.LastIndexOf("×");
        if (timesIdx > 0 && int.TryParse(text.Substring(timesIdx + 1).Trim(), out var count))
            BagItemCountSpinner.Value = count;

        var itemPart = timesIdx > 0 ? text.Substring(0, timesIdx).Trim() : text;
        if (ItemCatalog.TryParseChoiceId(itemPart, GameInfo.Strings.Item, out var id))
        {
            BagItemAutoBox.Text = ItemCatalog.FormatItemChoice(id);
            BagItemSpritePreview.Source = SpriteProvider.GetItemSprite(id);
        }
    }

    private void OnBagItemAutoLostFocus(object? sender, RoutedEventArgs e)
    {
        if (ItemCatalog.TryParseChoiceId(BagItemAutoBox.Text, GameInfo.Strings.Item, out var id) && id > 0)
            BagItemSpritePreview.Source = SpriteProvider.GetItemSprite(id);
    }

    private void OnAddBagItemClick(object? sender, RoutedEventArgs e)
    {
        if (_sav is null || PocketPicker.SelectedIndex < 0)
            return;

        if (!ItemCatalog.TryParseChoiceId(BagItemAutoBox.Text, GameInfo.Strings.Item, out var itemId) || itemId <= 0)
        {
            BagStatusText.Text = "Pick a valid item name or ID.";
            return;
        }

        int count = Math.Max(0, (int)(BagItemCountSpinner.Value ?? 1));
        if (_sav is SAV8BS sav8bs)
        {
            if (itemId > sav8bs.MaxItemID)
            {
                BagStatusText.Text = $"Item ID {itemId} exceeds MaxItemID ({sav8bs.MaxItemID}).";
                return;
            }
            if (!ItemCatalog.SetBdspItemCount(sav8bs, itemId, Math.Clamp(count, 0, 999)))
            {
                BagStatusText.Text = "Could not access BDSP item buffer.";
                return;
            }
            if (PocketPicker.SelectedIndex != 0)
                PocketPicker.SelectedIndex = 0;
            RefreshBagList();
            BagStatusText.Text = $"Saved {ItemCatalog.GetItemName(itemId)} ({itemId}) ×{count} to BDSP Bag.";
            return;
        }

        var pouches = _sav.Inventory;
        var pouch = pouches[PocketPicker.SelectedIndex];
        if (!ItemCatalog.UpsertItemInPouch(pouch, itemId, count))
        {
            BagStatusText.Text = "Pocket is full.";
            return;
        }
        _sav.Inventory = pouches;
        RefreshBagList();
        BagStatusText.Text = $"Updated {ItemCatalog.GetItemName(itemId)} ({itemId}) ×{count}.";
    }

    private void OnRemoveBagItemClick(object? sender, RoutedEventArgs e)
    {
        BagItemCountSpinner.Value = 0;
        OnAddBagItemClick(sender, e);
    }

    private void OnGrantMegaKitClick(object? sender, RoutedEventArgs e)
    {
        if (_sav is null)
            return;

        var kitIds = new[]
        {
            ItemCatalog.CharizarditeX, ItemCatalog.CharizarditeY, ItemCatalog.Absolite, ItemCatalog.AbsoliteZ,
            ItemCatalog.RedOrb, ItemCatalog.BlueOrb,
            ItemCatalog.MegaBracelet, ItemCatalog.MegaRing, ItemCatalog.KeyStone
        };

        if (_sav is SAV8BS sav8bs)
        {
            foreach (var id in kitIds)
                if (id <= sav8bs.MaxItemID)
                    ItemCatalog.SetBdspItemCount(sav8bs, id, 1);
            PocketPicker.SelectedIndex = 0;
            RefreshBagList();
            BagStatusText.Text = "Granted Mega Key Items, Primal Orbs (Red/Blue), Charizardite X/Y, and Absolite / Absolite Z!";
        }
    }

    private void OnGrantAllMegaStonesClick(object? sender, RoutedEventArgs e)
    {
        if (_sav is null)
            return;

        int added = 0;
        if (_sav is SAV8BS sav8bs)
        {
            foreach (var id in ItemCatalog.MegaStoneNames.Keys)
                if (id <= sav8bs.MaxItemID && ItemCatalog.SetBdspItemCount(sav8bs, id, 1))
                    added++;
            foreach (var id in new[] { ItemCatalog.RedOrb, ItemCatalog.BlueOrb, ItemCatalog.MegaBracelet, ItemCatalog.MegaRing, ItemCatalog.KeyStone })
                if (id <= sav8bs.MaxItemID)
                    ItemCatalog.SetBdspItemCount(sav8bs, id, 1);
            PocketPicker.SelectedIndex = 0;
            RefreshBagList();
            BagStatusText.Text = $"Granted all {added} Mega Stones + Primal Orbs + Mega Key Items!";
        }
    }

    // ==================== SAV / TRAINER / POKÉDEX TAB ====================

    private void OnApplyTrainerClick(object? sender, RoutedEventArgs e)
    {
        if (_sav is null)
            return;

        if (!string.IsNullOrWhiteSpace(TrainerNameBox.Text))
            _sav.OT = TrainerNameBox.Text.Trim();
        _sav.Gender = (byte)(TrainerGenderCombo.SelectedIndex == 1 ? 1 : 0);
        _sav.TID16 = (ushort)Math.Clamp((int)(SavTidSpinner.Value ?? 0), 0, 65535);
        _sav.SID16 = (ushort)Math.Clamp((int)(SavSidSpinner.Value ?? 0), 0, 65535);
        _sav.Money = (uint)Math.Clamp((long)(MoneySpinner.Value ?? 0), 0, 9999999);
        _sav.PlayedHours = Math.Clamp((int)(PlayedHoursSpinner.Value ?? 0), 0, 9999);
        _sav.PlayedMinutes = Math.Clamp((int)(PlayedMinutesSpinner.Value ?? 0), 0, 59);
        _sav.PlayedSeconds = Math.Clamp((int)(PlayedSecondsSpinner.Value ?? 0), 0, 59);
        _sav.Language = Math.Clamp((int)(LanguageSpinner.Value ?? 2), 1, 10);

        SaveSummaryBadge.Text = $"OT: {_sav.OT}  •  TID: {_sav.TID16:D5}  •  {_sav.Version}";
        TrainerStatusText.Text = "Trainer info applied! Click Save (+ .bak) to write.";
    }

    private void RegisterInDex(PKM pk)
    {
        if (_sav is SAV8BSLuminescent lumi)
            lumi.Zukan.SetDex(pk);
        else if (_sav is SAV8BS bs)
            bs.Zukan.SetDex(pk);
        else if (_sav is not null)
        {
            _sav.SetSeen(pk.Species, true);
            _sav.SetCaught(pk.Species, true);
        }
    }

    private void OnRegisterOwnedPokedexClick(object? sender, RoutedEventArgs e)
    {
        if (_sav is null)
            return;
        int count = 0;
        for (int i = 0; i < 6; i++)
        {
            var pk = _sav.GetPartySlotAtIndex(i);
            if (pk.Species > 0) { RegisterInDex(pk); count++; }
        }
        for (int b = 0; b < _sav.BoxCount; b++)
        {
            for (int s = 0; s < _sav.BoxSlotCount; s++)
            {
                var pk = _sav.GetBoxSlotAtIndex(b, s);
                if (pk.Species > 0) { RegisterInDex(pk); count++; }
            }
        }
        SavToolsStatusText.Text = $"Registered {count} owned Pokémon in Pokédex.";
    }

    private void OnCompletePokedexClick(object? sender, RoutedEventArgs e)
    {
        if (_sav is null)
            return;
        int max = Math.Min(493, (int)_sav.MaxSpeciesID);
        for (ushort sp = 1; sp <= max; sp++)
        {
            var dummy = _sav.BlankPKM;
            dummy.Species = sp;
            RegisterInDex(dummy);
        }
        SavToolsStatusText.Text = $"Registered National Dex species 1–{max} in Pokédex.";
    }
}
