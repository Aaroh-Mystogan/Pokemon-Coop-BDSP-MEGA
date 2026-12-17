using Avalonia;
using Avalonia.Controls;
using Avalonia.Layout;
using Avalonia.Media;

namespace PKLumiHex.Mac;

/// <summary>
/// Simple reusable modal dialog for displaying Legality Reports or importing Showdown sets.
/// </summary>
public sealed class TextDialog : Window
{
    public string? ResultText { get; private set; }

    public TextDialog(string title, string initialText, bool isReadOnly, string okLabel = "OK")
    {
        Title = title;
        Width = 540;
        Height = 400;
        WindowStartupLocation = WindowStartupLocation.CenterOwner;

        var box = new TextBox
        {
            Text = initialText,
            AcceptsReturn = true,
            TextWrapping = TextWrapping.Wrap,
            IsReadOnly = isReadOnly,
            FontFamily = new FontFamily("Menlo, Consolas, monospace"),
            FontSize = 12
        };

        var okBtn = new Button
        {
            Content = okLabel,
            Classes = { "primary" },
            MinWidth = 90
        };
        okBtn.Click += (_, _) =>
        {
            ResultText = box.Text;
            Close(true);
        };

        var cancelBtn = new Button
        {
            Content = isReadOnly ? "Close" : "Cancel",
            Classes = { "subtle" },
            MinWidth = 80
        };
        cancelBtn.Click += (_, _) => Close(false);

        var btnRow = new StackPanel
        {
            Orientation = Orientation.Horizontal,
            HorizontalAlignment = HorizontalAlignment.Right,
            Spacing = 8,
            Margin = new Thickness(0, 10, 0, 0)
        };
        if (!isReadOnly)
            btnRow.Children.Add(cancelBtn);
        btnRow.Children.Add(okBtn);

        var dock = new DockPanel { Margin = new Thickness(14) };
        DockPanel.SetDock(btnRow, Dock.Bottom);
        dock.Children.Add(btnRow);
        dock.Children.Add(box);
        Content = dock;
    }
}
