using Avalonia;
using Avalonia.Controls;
using Avalonia.Input;
using Avalonia.Layout;
using Avalonia.Media;
using PKHeX.Core;

namespace PKLumiHex.Mac;

public readonly record struct SlotAddress(bool IsParty, int Box, int Slot);

/// <summary>
/// Visual Pokémon slot tile used in both the 6×5 Box grid and the 6-slot Party strip.
/// Supports sprite + shiny + held-item overlays, hover tooltip, drag-and-drop (including Finder .pb8 drops),
/// and a full Windows PKHeX right-click context menu.
/// </summary>
public sealed class SlotTile : Border
{
    public const string DragFormat = "PKLumiHex.SlotAddress";

    private readonly Image _pokeImage;
    private readonly Image _itemImage;
    private readonly Image _shinyImage;
    private readonly TextBlock _levelBadge;
    private readonly TextBlock _emptyLabel;

    private Point _pressPos;
    private bool _pointerDown;
    private bool _hasPokemon;

    public SlotAddress Address { get; set; }

    public event Action<SlotAddress>? SlotClicked;
    public event Action<SlotAddress>? ViewRequested;
    public event Action<SlotAddress>? SetRequested;
    public event Action<SlotAddress>? DeleteRequested;
    public event Action<SlotAddress>? CloneRequested;
    public event Action<SlotAddress>? MoveToOtherContainerRequested;
    public event Action<SlotAddress>? ExportPb8Requested;
    public event Action<SlotAddress>? CopyShowdownRequested;
    public event Action<SlotAddress, SlotAddress>? SlotDropped;
    public event Action<SlotAddress, string>? FileDropped;

    public SlotTile(SlotAddress address)
    {
        Address = address;
        Classes.Add("slotTile");
        MinWidth = 76;
        MinHeight = 68;
        Margin = new Thickness(2);
        Padding = new Thickness(3);

        var grid = new Grid();

        _emptyLabel = new TextBlock
        {
            Text = address.IsParty ? $"P{address.Slot + 1}" : $"{address.Slot + 1}",
            FontSize = 10,
            Foreground = new SolidColorBrush(Color.Parse("#475569")),
            HorizontalAlignment = HorizontalAlignment.Center,
            VerticalAlignment = VerticalAlignment.Center
        };

        _pokeImage = new Image
        {
            Stretch = Stretch.Uniform,
            Width = 54,
            Height = 48,
            HorizontalAlignment = HorizontalAlignment.Center,
            VerticalAlignment = VerticalAlignment.Center
        };

        _shinyImage = new Image
        {
            Source = SpriteProvider.GetShinyOverlay(),
            Width = 14,
            Height = 14,
            HorizontalAlignment = HorizontalAlignment.Right,
            VerticalAlignment = VerticalAlignment.Top,
            IsVisible = false
        };

        _itemImage = new Image
        {
            Width = 18,
            Height = 18,
            HorizontalAlignment = HorizontalAlignment.Right,
            VerticalAlignment = VerticalAlignment.Bottom,
            IsVisible = false
        };

        _levelBadge = new TextBlock
        {
            FontSize = 9,
            FontWeight = FontWeight.SemiBold,
            Foreground = new SolidColorBrush(Color.Parse("#CBD5E1")),
            HorizontalAlignment = HorizontalAlignment.Left,
            VerticalAlignment = VerticalAlignment.Bottom,
            IsVisible = false
        };

        grid.Children.Add(_emptyLabel);
        grid.Children.Add(_pokeImage);
        grid.Children.Add(_shinyImage);
        grid.Children.Add(_itemImage);
        grid.Children.Add(_levelBadge);
        Child = grid;

        BuildContextMenu();

        DragDrop.SetAllowDrop(this, true);
        AddHandler(DragDrop.DragOverEvent, OnDragOver);
        AddHandler(DragDrop.DragLeaveEvent, OnDragLeave);
        AddHandler(DragDrop.DropEvent, OnDrop);
    }

    private void BuildContextMenu()
    {
        var menu = new ContextMenu();

        var viewItem = new MenuItem { Header = "View (Load into Editor)" };
        viewItem.Click += (_, _) => ViewRequested?.Invoke(Address);

        var setItem = new MenuItem { Header = "Set (Write Editor Pokémon Here)" };
        setItem.Click += (_, _) => SetRequested?.Invoke(Address);

        var deleteItem = new MenuItem { Header = "Delete (Clear Slot)" };
        deleteItem.Click += (_, _) => DeleteRequested?.Invoke(Address);

        var cloneItem = new MenuItem { Header = "Clone to First Open Slot" };
        cloneItem.Click += (_, _) => CloneRequested?.Invoke(Address);

        var moveItem = new MenuItem
        {
            Header = Address.IsParty ? "Move to First Open Box Slot" : "Move to Party"
        };
        moveItem.Click += (_, _) => MoveToOtherContainerRequested?.Invoke(Address);

        var exportItem = new MenuItem { Header = "Export .pb8..." };
        exportItem.Click += (_, _) => ExportPb8Requested?.Invoke(Address);

        var showdownItem = new MenuItem { Header = "Copy Showdown Set" };
        showdownItem.Click += (_, _) => CopyShowdownRequested?.Invoke(Address);

        menu.Items.Add(viewItem);
        menu.Items.Add(setItem);
        menu.Items.Add(new Separator());
        menu.Items.Add(moveItem);
        menu.Items.Add(cloneItem);
        menu.Items.Add(deleteItem);
        menu.Items.Add(new Separator());
        menu.Items.Add(exportItem);
        menu.Items.Add(showdownItem);

        ContextMenu = menu;
    }

    public void UpdateSlot(PKM? pk, bool isSelected, bool isSearchMatch)
    {
        Classes.Set("selected", isSelected);
        Classes.Set("match", isSearchMatch);

        if (pk is null || pk.Species == 0)
        {
            _hasPokemon = false;
            _pokeImage.Source = null;
            _itemImage.Source = null;
            _itemImage.IsVisible = false;
            _shinyImage.IsVisible = false;
            _levelBadge.IsVisible = false;
            _emptyLabel.IsVisible = true;
            ToolTip.SetTip(this, Address.IsParty
                ? $"Party Slot {Address.Slot + 1} — Empty\nRight-click → Set to place a Pokémon here."
                : $"Box {Address.Box + 1}, Slot {Address.Slot + 1} — Empty\nRight-click → Set to place a Pokémon here.");
            return;
        }

        _hasPokemon = true;
        _emptyLabel.IsVisible = false;
        _pokeImage.Source = SpriteProvider.GetPokemonSprite(pk);
        _shinyImage.IsVisible = pk.IsShiny;

        if (pk.HeldItem > 0)
        {
            _itemImage.Source = SpriteProvider.GetItemSprite(pk.HeldItem);
            _itemImage.IsVisible = true;
        }
        else
        {
            _itemImage.Source = null;
            _itemImage.IsVisible = false;
        }

        _levelBadge.Text = pk.IsEgg ? "Egg" : $"Lv{pk.CurrentLevel}";
        _levelBadge.IsVisible = true;

        var speciesName = ItemCatalog.GetSpeciesName(pk.Species);
        var shinyTag = pk.IsShiny ? " ★" : "";
        var itemLine = pk.HeldItem > 0 ? ItemCatalog.GetItemName(pk.HeldItem) : "None";
        var natureLine = ItemCatalog.GetNatureName(pk.StatNature);
        var moves = new[] { pk.Move1, pk.Move2, pk.Move3, pk.Move4 }
            .Where(m => m > 0)
            .Select(ItemCatalog.GetMoveName);

        ToolTip.SetTip(this,
            $"{speciesName}{shinyTag} (Lv.{pk.CurrentLevel})\n" +
            $"Item: {itemLine}  •  Nature: {natureLine}\n" +
            $"IVs: {pk.IV_HP}/{pk.IV_ATK}/{pk.IV_DEF}/{pk.IV_SPA}/{pk.IV_SPD}/{pk.IV_SPE}\n" +
            $"Moves: {string.Join(", ", moves)}");
    }

    protected override void OnPointerPressed(PointerPressedEventArgs e)
    {
        base.OnPointerPressed(e);
        if (e.GetCurrentPoint(this).Properties.IsLeftButtonPressed)
        {
            _pressPos = e.GetPosition(this);
            _pointerDown = true;
            SlotClicked?.Invoke(Address);
        }
    }

    protected override void OnPointerReleased(PointerReleasedEventArgs e)
    {
        base.OnPointerReleased(e);
        _pointerDown = false;
    }

    protected override async void OnPointerMoved(PointerEventArgs e)
    {
        base.OnPointerMoved(e);
        if (!_pointerDown || !_hasPokemon)
            return;

        if (!e.GetCurrentPoint(this).Properties.IsLeftButtonPressed)
        {
            _pointerDown = false;
            return;
        }

        var pos = e.GetPosition(this);
        if (Math.Abs(pos.X - _pressPos.X) < 6 && Math.Abs(pos.Y - _pressPos.Y) < 6)
            return;

        _pointerDown = false;
        var data = new DataObject();
        data.Set(DragFormat, Address);
        await DragDrop.DoDragDrop(e, data, DragDropEffects.Move | DragDropEffects.Copy);
    }

    private void OnDragOver(object? sender, DragEventArgs e)
    {
        if (e.Data.Contains(DragFormat) || e.Data.Contains(DataFormats.Files))
        {
            e.DragEffects = DragDropEffects.Move;
            Classes.Set("dragover", true);
            e.Handled = true;
        }
        else
        {
            e.DragEffects = DragDropEffects.None;
        }
    }

    private void OnDragLeave(object? sender, DragEventArgs e)
    {
        Classes.Set("dragover", false);
    }

    private void OnDrop(object? sender, DragEventArgs e)
    {
        Classes.Set("dragover", false);
        if (e.Data.Contains(DragFormat) && e.Data.Get(DragFormat) is SlotAddress source)
        {
            if (source != Address)
                SlotDropped?.Invoke(source, Address);
            e.Handled = true;
            return;
        }

        if (e.Data.Contains(DataFormats.Files))
        {
            var files = e.Data.GetFiles();
            var first = files?.FirstOrDefault();
            var path = first?.Path.LocalPath;
            if (!string.IsNullOrEmpty(path))
            {
                FileDropped?.Invoke(Address, path);
                e.Handled = true;
            }
        }
    }
}
