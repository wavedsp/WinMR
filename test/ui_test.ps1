param(
  [string]$Sample,
  [string]$Executable = (Join-Path $PSScriptRoot '..\bin\WinMR.exe'),
  [string]$Artifacts = (Join-Path $env:TEMP ('winmr-ui-' + [guid]::NewGuid().ToString('N'))),
  [switch]$DividerOnly
)
$ErrorActionPreference = 'Stop'
New-Item -ItemType Directory -Path $Artifacts -Force | Out-Null
$profile = Join-Path $Artifacts 'profile'
$fixture = Join-Path $Artifacts 'reader-fixture.md'
$content = "# Working notes`n`n"
for ($i = 1; $i -le 35; $i++) {
  $content += "## Section $i`n`nNeedle repeated $i. " + ('Reading text. ' * 60) + "`n`n"
}
[IO.File]::WriteAllText($fixture, $content)
if (!$Sample) { $Sample = $fixture }

Add-Type @'
using System;
using System.Text;
using System.Runtime.InteropServices;
public static class WinMRUI {
  [StructLayout(LayoutKind.Sequential)] public struct Point { public int X, Y; }
  [StructLayout(LayoutKind.Sequential)] public struct Rect { public int Left, Top, Right, Bottom; }
  [StructLayout(LayoutKind.Sequential)] public struct Range { public int Min, Max; }
  [StructLayout(LayoutKind.Sequential)] struct GuiInfo {
    public uint Size, Flags; public IntPtr Active, Focus, Capture, MenuOwner, MoveSize, Caret;
    public Rect CaretRect;
  }
  [StructLayout(LayoutKind.Sequential)] struct ScrollInfo {
    public uint Size, Mask; public int Min, Max; public uint Page; public int Position, Track;
  }
  [StructLayout(LayoutKind.Sequential)] struct CopyData {
    public IntPtr Tag; public uint Size; public IntPtr Data;
  }
  [DllImport("user32.dll")] public static extern IntPtr GetDlgItem(IntPtr window, int id);
  [DllImport("user32.dll")] public static extern uint GetDpiForWindow(IntPtr window);
  [DllImport("user32.dll")] public static extern IntPtr SetThreadDpiAwarenessContext(IntPtr context);
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr window, out Rect rect);
  [DllImport("user32.dll")] static extern bool GetClientRect(IntPtr window, out Rect rect);
  [DllImport("user32.dll")] static extern IntPtr GetParent(IntPtr window);
  [DllImport("user32.dll")] public static extern IntPtr GetWindow(IntPtr window, uint command);
  [DllImport("user32.dll")] public static extern bool IsWindowEnabled(IntPtr window);
  [DllImport("user32.dll", EntryPoint = "PostMessageW")] public static extern bool PostMessage(IntPtr window, uint message, IntPtr wparam, IntPtr lparam);
  [DllImport("user32.dll")] static extern int MapWindowPoints(IntPtr from, IntPtr to, ref Point point, uint count);
  [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr window, out uint process);
  [DllImport("user32.dll")] static extern bool GetGUIThreadInfo(uint thread, ref GuiInfo info);
  [DllImport("user32.dll")] static extern IntPtr GetDC(IntPtr window);
  [DllImport("user32.dll")] static extern int ReleaseDC(IntPtr window, IntPtr dc);
  [DllImport("user32.dll")] public static extern bool UpdateWindow(IntPtr window);
  [DllImport("user32.dll")] public static extern bool RedrawWindow(IntPtr window, IntPtr rect, IntPtr region, uint flags);
  [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr window, int command);
  [DllImport("gdi32.dll")] static extern uint GetPixel(IntPtr dc, int x, int y);
  [DllImport("kernel32.dll")] static extern IntPtr OpenProcess(uint access, bool inherit, uint process);
  [DllImport("kernel32.dll")] static extern IntPtr VirtualAllocEx(IntPtr process, IntPtr address, UIntPtr size, uint type, uint protect);
  [DllImport("kernel32.dll")] static extern bool ReadProcessMemory(IntPtr process, IntPtr address, out Point point, UIntPtr size, out UIntPtr read);
  [DllImport("kernel32.dll")] static extern bool VirtualFreeEx(IntPtr process, IntPtr address, UIntPtr size, uint type);
  [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr handle);
  [DllImport("user32.dll", EntryPoint = "SendMessageW", CharSet = CharSet.Unicode, SetLastError = true)] static extern IntPtr SetTextMessage(IntPtr window, uint message, IntPtr zero, string text);
  public static bool SetWindowText(IntPtr window, string text) {
    return SetTextMessage(window, 0xc, IntPtr.Zero, text) != IntPtr.Zero;
  }
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetWindowText(IntPtr window, StringBuilder text, int length);
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern IntPtr SendMessage(IntPtr window, uint message, IntPtr wparam, IntPtr lparam);
  [DllImport("user32.dll", EntryPoint = "SendMessageW", CharSet = CharSet.Unicode)] static extern IntPtr TextMessage(IntPtr window, uint message, IntPtr count, StringBuilder text);
  [DllImport("user32.dll", EntryPoint = "SendMessageW")] static extern IntPtr SelectionMessage(IntPtr window, uint message, out int start, out int end);
  [DllImport("user32.dll", EntryPoint = "SendMessageW")] static extern IntPtr RectangleMessage(IntPtr window, uint message, IntPtr zero, out Rect rect);
  [DllImport("user32.dll")] static extern bool GetScrollInfo(IntPtr window, int bar, ref ScrollInfo info);
  [DllImport("user32.dll", EntryPoint = "SendMessageW")] static extern IntPtr CopyMessage(IntPtr window, uint message, IntPtr zero, ref CopyData data);
  [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr window, IntPtr dc, uint flags);
  [DllImport("kernel32.dll", CharSet = CharSet.Unicode)] static extern uint GetPrivateProfileString(string section, string key, string fallback, StringBuilder output, uint count, string file);
  public static string Setting(string file, string key) {
    var value = new StringBuilder(32768);
    GetPrivateProfileString("WinMR", key, "", value, 32768, file);
    return value.ToString();
  }
  public static string Title(IntPtr window) {
    var value = new StringBuilder(32768); GetWindowText(window, value, value.Capacity); return value.ToString();
  }
  public static string Text(IntPtr window) {
    int count = (int)SendMessage(window, 0xe, IntPtr.Zero, IntPtr.Zero);
    var text = new StringBuilder(count + 1);
    TextMessage(window, 0xd, (IntPtr)text.Capacity, text);
    return text.ToString();
  }
  public static Range Selection(IntPtr window) {
    var range = new Range(); SelectionMessage(window, 0xb0, out range.Min, out range.Max); return range;
  }
  public static Point Scroll(IntPtr window) {
    var info = new ScrollInfo { Size = (uint)Marshal.SizeOf<ScrollInfo>(), Mask = 4 };
    GetScrollInfo(window, 1, ref info); return new Point { Y = info.Position };
  }
  public static bool Focused(IntPtr window) {
    uint process;
    uint thread = GetWindowThreadProcessId(window, out process);
    var info = new GuiInfo { Size = (uint)Marshal.SizeOf<GuiInfo>() };
    return GetGUIThreadInfo(thread, ref info) && info.Focus == window;
  }
  public static uint CenterColor(IntPtr window) {
    Rect rect; GetClientRect(window, out rect);
    var dc = GetDC(window);
    try { return GetPixel(dc, rect.Right / 2, rect.Bottom / 2); }
    finally { ReleaseDC(window, dc); }
  }
  public static string DividerIssue(IntPtr window, uint expected) {
    Rect rect; GetClientRect(window, out rect);
    var dc = GetDC(window);
    try {
      for (int y = 0; y < rect.Bottom; y++)
        for (int x = 0; x < rect.Right; x++) {
          uint pixel = GetPixel(dc, x, y);
          if (pixel != expected)
            return "pixel=" + x + "," + y + "; color=" + pixel.ToString("x");
        }
      return null;
    } finally { ReleaseDC(window, dc); }
  }
  public static string MarginIssue;
  public static bool CleanTopMargin(IntPtr window) {
    Rect rect; GetClientRect(window, out rect);
    Rect format; RectangleMessage(window, 0xb2, IntPtr.Zero, out format);
    double scale = GetDpiForWindow(window) / 96.0;
    int height = (int)(18 * scale);
    var origin = new Point();
    var target = window;
    if (format.Top == 0) {
      target = GetParent(window);
      MapWindowPoints(window, target, ref origin, 1);
      origin.Y -= height;
    }
    var dc = GetDC(target);
    int measured = 0;
    try {
      for (int y = 0; y < height; y += 2)
        for (int x = (int)(28 * scale); x < rect.Right - (int)(28 * scale); x += 7) {
          uint pixel = GetPixel(dc, origin.X + x, origin.Y + y);
          if (pixel == uint.MaxValue) continue;
          measured++;
          if (pixel != 0x140e0a) {
            MarginIssue = "pixel=" + x + "," + y + "; color=" + pixel.ToString("x") +
              "; formatting top=" + format.Top + ", bottom=" + format.Bottom;
            return false;
          }
        }
      MarginIssue = "No visible margin pixels could be measured.";
      return measured > 0;
    } finally { ReleaseDC(target, dc); }
  }
  public static bool SelectionVisible(IntPtr window) {
    var range = Selection(window);
    uint id; GetWindowThreadProcessId(window, out id);
    var process = OpenProcess(0x18, false, id);
    if (process == IntPtr.Zero) throw new InvalidOperationException("Cannot inspect test reader geometry.");
    var memory = IntPtr.Zero;
    try {
      memory = VirtualAllocEx(process, IntPtr.Zero, (UIntPtr)8, 0x3000, 4);
      if (memory == IntPtr.Zero) throw new InvalidOperationException("Cannot allocate test reader point.");
      SendMessage(window, 0x426, memory, (IntPtr)range.Min);
      Point point; UIntPtr read;
      if (!ReadProcessMemory(process, memory, out point, (UIntPtr)8, out read) || read.ToUInt64() != 8)
        throw new InvalidOperationException("Cannot read test reader point.");
      Rect format; RectangleMessage(window, 0xb2, IntPtr.Zero, out format);
      return point.Y >= format.Top && point.Y < format.Bottom;
    } finally {
      if (memory != IntPtr.Zero) VirtualFreeEx(process, memory, UIntPtr.Zero, 0x8000);
      CloseHandle(process);
    }
  }
  public static void SetScroll(IntPtr window, int y) {
    SendMessage(window, 0x115, (IntPtr)((y << 16) | 4), IntPtr.Zero);
  }
  public static void Open(IntPtr window, string path) {
    var memory = Marshal.StringToHGlobalUni(path + "\n");
    try {
      var copy = new CopyData { Tag = (IntPtr)1, Size = (uint)((path.Length + 2) * 2), Data = memory };
      CopyMessage(window, 0x4a, IntPtr.Zero, ref copy);
    } finally { Marshal.FreeHGlobal(memory); }
  }
  delegate bool EnumProc(IntPtr window, IntPtr data);
  [DllImport("user32.dll")] static extern bool EnumThreadWindows(uint thread, EnumProc callback, IntPtr data);
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetClassName(IntPtr window, StringBuilder name, int count);
  [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr window);
  // A top-level window of the given class owned by `owner`; zero when none.
  public static IntPtr Owned(IntPtr owner, string className, bool visibleOnly = true) {
    uint process;
    uint thread = GetWindowThreadProcessId(owner, out process);
    IntPtr found = IntPtr.Zero;
    EnumThreadWindows(thread, (window, data) => {
      var name = new StringBuilder(256);
      GetClassName(window, name, name.Capacity);
      if (name.ToString() == className && GetWindow(window, 4) == owner && (!visibleOnly || IsWindowVisible(window))) {
        found = window; return false;
      }
      return true;
    }, IntPtr.Zero);
    return found;
  }
  public static uint TreeBackground(IntPtr tree) { return (uint)(long)SendMessage(tree, 0x111f, IntPtr.Zero, IntPtr.Zero); }
  public static int ClientWidth(IntPtr window) { Rect rect; GetClientRect(window, out rect); return rect.Right; }
  [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr window, IntPtr after, int x, int y, int width, int height, uint flags);
  public static void Click(IntPtr window, int x, int y, bool middle = false) {
    var point = (IntPtr)((y << 16) | (x & 65535));
    SendMessage(window, middle ? 0x208u : 0x202u, IntPtr.Zero, point);
  }
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern IntPtr FindWindow(string className, string title);
  [DllImport("user32.dll")] static extern int GetMenuItemCount(IntPtr menu);
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetMenuString(IntPtr menu, uint item, StringBuilder text, int length, uint flags);
  // The items of an open popup menu window (class #32768), separators as "".
  public static string[] MenuItems(IntPtr menuWindow) {
    var menu = SendMessage(menuWindow, 0x1e1, IntPtr.Zero, IntPtr.Zero);   // MN_GETHMENU
    int count = GetMenuItemCount(menu);
    var items = new string[Math.Max(count, 0)];
    for (int i = 0; i < items.Length; i++) {
      var text = new StringBuilder(256);
      GetMenuString(menu, (uint)i, text, text.Capacity, 0x400);   // MF_BYPOSITION
      items[i] = text.ToString();
    }
    return items;
  }
}
'@
[void][WinMRUI]::SetThreadDpiAwarenessContext([IntPtr](-4))

function Assert($Condition, [string]$Message) {
  if (!$Condition) { throw $Message }
}
function Wait-Until([scriptblock]$Condition, [string]$Message) {
  $deadline = [DateTime]::UtcNow.AddSeconds(10)
  do {
    $passed = & $Condition
    if ($passed) { return }
    Start-Sleep -Milliseconds 50
  } while ([DateTime]::UtcNow -lt $deadline)
  throw $Message
}
function Start-Reader([string[]]$Files, [string]$ProfileDirectory = $profile) {
  $arguments = @('--profile', "`"$ProfileDirectory`"") + @($Files | ForEach-Object { "`"$_`"" })
  $p = Start-Process -FilePath $executable -ArgumentList $arguments -PassThru
  Wait-Until { $p.Refresh(); $p.MainWindowHandle -ne 0 } 'Native window did not appear.'
  return $p
}
function Close-Reader($Process) {
  $Process.Refresh()
  [void][WinMRUI]::SendMessage($Process.MainWindowHandle, 0x10, [IntPtr]::Zero, [IntPtr]::Zero)
  $exited = $Process.WaitForExit(5000)
  if (!$exited) { Stop-Process -Id $Process.Id; throw 'Native app failed to close.' }
}

function Save-Screenshot([IntPtr]$Window, [string]$Path) {
  Add-Type -AssemblyName System.Drawing
  $rect = [WinMRUI+Rect]::new()
  [void][WinMRUI]::GetWindowRect($Window, [ref]$rect)
  $bitmap = [Drawing.Bitmap]::new($rect.Right - $rect.Left, $rect.Bottom - $rect.Top)
  $graphics = [Drawing.Graphics]::FromImage($bitmap)
  $dc = $graphics.GetHdc()
  try { [void][WinMRUI]::PrintWindow($Window, $dc, 2) } finally { $graphics.ReleaseHdc($dc) }
  $bitmap.Save($Path, [Drawing.Imaging.ImageFormat]::Png)
  $graphics.Dispose()
  $bitmap.Dispose()
}

function Assert-CleanDivider([uint32]$Color) {
  [void][WinMRUI]::RedrawWindow($splitter, [IntPtr]::Zero, [IntPtr]::Zero, 0x105)
  for ($step = 0; $step -lt 24; $step++) {
    $direction = if ($step -lt 12) { -120 } else { 120 }
    [void][WinMRUI]::SendMessage($tree, 0x20a, [IntPtr]($direction -shl 16), [IntPtr]::Zero)
    [void][WinMRUI]::RedrawWindow($tree, [IntPtr]::Zero, [IntPtr]::Zero, 0x505)
    $issue = [WinMRUI]::DividerIssue($splitter, $Color)
    Assert (!$issue) "TOC scrolling overwrote the divider at step $step ($issue)."
  }
}

$process = $null
try {
  $freshProfile = Join-Path $Artifacts 'fresh-profile'
  Remove-Item $freshProfile -Recurse -Force -ErrorAction SilentlyContinue
  $process = Start-Reader -Files @() -ProfileDirectory $freshProfile
  $freshIni = Join-Path $freshProfile 'settings.ini'
  Assert ([WinMRUI]::Setting($freshIni, 'SidebarWidth') -eq '280') 'Default settings were not created at startup.'
  Close-Reader $process
  $process = $null
  $process = Start-Reader -Files @($fixture, $Sample)
  $window = $process.MainWindowHandle
  $reader = [WinMRUI]::GetDlgItem($window, 1)
  $tree = [WinMRUI]::GetDlgItem($window, 2)
  $splitter = [WinMRUI]::GetDlgItem($window, 3)
  $search = [WinMRUI]::GetDlgItem($window, 4)
  $scale = [WinMRUI]::GetDpiForWindow($window) / 96.0
  Wait-Until { ([WinMRUI]::Text($reader)).Length -gt 100 } 'Document did not render.'
  Assert-CleanDivider 0x211713
  if ($DividerOnly) {
    [void][WinMRUI]::SendMessage($splitter, 0x100, [IntPtr]0x24, [IntPtr]::Zero)
    Assert-CleanDivider 0x211713
    [void][WinMRUI]::SendMessage($splitter, 0x100, [IntPtr]0x23, [IntPtr]::Zero)
    Assert-CleanDivider 0x211713
    [void][WinMRUI]::SendMessage($window, 0x111, [IntPtr]109, [IntPtr]::Zero)
    Assert-CleanDivider 0xe9e8e7
    Write-Output "PASS: divider stays uniform while scrolling in both themes and at minimum/maximum sidebar widths. Artifacts: $Artifacts"
    return
  }
  if ($Sample -ne $fixture) {
    [void][WinMRUI]::ShowWindow($window, 3)
    Start-Sleep -Milliseconds 350
    for ($position = 37; $position -le 3600; $position += 150) {
      [WinMRUI]::SetScroll($reader, $position)
      [void][WinMRUI]::SendMessage($splitter, 0x201, [IntPtr]1, [IntPtr]::Zero)
      [void][WinMRUI]::SendMessage($splitter, 0x200, [IntPtr]1, [IntPtr]([int](6 * $scale)))
      [void][WinMRUI]::SendMessage($splitter, 0x202, [IntPtr]::Zero, [IntPtr]::Zero)
      [void][WinMRUI]::SendMessage($reader, 0x20a, [IntPtr](-120 -shl 16), [IntPtr]::Zero)
      [void][WinMRUI]::UpdateWindow($window)
      [void][WinMRUI]::UpdateWindow($reader)
      $cleanMargin = [WinMRUI]::CleanTopMargin($reader)
      Assert $cleanMargin "Scrolling left stale text in the top margin at scroll position $position ($([WinMRUI]::MarginIssue))."
    }
    Save-Screenshot $window (Join-Path $Artifacts 'WinMR-scrolled.png')
    [void][WinMRUI]::ShowWindow($window, 9)
    Start-Sleep -Milliseconds 350
    [WinMRUI]::SetScroll($reader, 0)
  }

  Save-Screenshot $window (Join-Path $Artifacts 'WinMR.png')
  [void][WinMRUI]::PostMessage($window, 0x111, [IntPtr]108, [IntPtr]::Zero)
  $dialog = [IntPtr]::Zero
  Wait-Until {
    $script:dialog = [WinMRUI]::Owned($window, '#32770')
    ([WinMRUI]::Title($script:dialog)) -eq 'About WinMR'
  } 'About dialog did not open.'
  Assert (([WinMRUI]::Text([WinMRUI]::GetDlgItem($dialog, 201))) -eq 'WinMR') 'About shows the wrong product name.'
  Assert (([WinMRUI]::Text([WinMRUI]::GetDlgItem($dialog, 202))) -eq 'Multi-Reader for Windows') 'About shows the wrong description.'
  Assert (([WinMRUI]::Text([WinMRUI]::GetDlgItem($dialog, 203))) -eq "Version $((Get-Item -LiteralPath $Executable).VersionInfo.ProductVersion)") 'About version does not match the file version.'
  Assert (![WinMRUI]::IsWindowEnabled($window)) 'About did not behave as a modal dialog.'
  Save-Screenshot $dialog (Join-Path $Artifacts 'WinMR-about.png')
  [void][WinMRUI]::SendMessage($dialog, 0x111, [IntPtr]1, [IntPtr]::Zero)
  Assert ([WinMRUI]::IsWindowEnabled($window)) 'Closing About did not re-enable the reader.'

  # Theme switch: palette, saved setting, and the document re-rendered.
  [void][WinMRUI]::SendMessage($window, 0x111, [IntPtr]109, [IntPtr]::Zero)
  Wait-Until { [WinMRUI]::Setting((Join-Path $profile 'settings.ini'), 'Theme') -eq 'light' } 'Light theme was not saved.'
  Assert ([WinMRUI]::TreeBackground($tree) -eq 0xf5f5f5) 'Contents did not switch to the light palette.'
  Assert-CleanDivider 0xe9e8e7
  Assert (([WinMRUI]::Text($reader)).Length -gt 100) 'Document vanished after switching theme.'
  Save-Screenshot $window (Join-Path $Artifacts 'WinMR-light.png')
  [void][WinMRUI]::SendMessage($window, 0x111, [IntPtr]109, [IntPtr]::Zero)
  Wait-Until { [WinMRUI]::Setting((Join-Path $profile 'settings.ini'), 'Theme') -eq 'dark' } 'Dark theme was not saved.'
  Assert ([WinMRUI]::TreeBackground($tree) -eq 0x0e0a07) 'Contents did not switch back to the dark palette.'

  [WinMRUI]::Click($window, [int](40 * $scale), [int](20 * $scale))
  Wait-Until { ([WinMRUI]::Title($window)).StartsWith('reader-fixture.md') } 'Tab switching failed.'

  # Right-click on a tab: its menu, then Copy Full Path / Copy File Name for that tab.
  Set-Clipboard -Value 'before'
  $tabPoint = [IntPtr]((([int](20 * $scale)) -shl 16) -bor [int](40 * $scale))
  [void][WinMRUI]::PostMessage($window, 0x205, [IntPtr]::Zero, $tabPoint)
  $menuWindow = [IntPtr]::Zero
  Wait-Until { $script:menuWindow = [WinMRUI]::FindWindow('#32768', $null); $script:menuWindow -ne [IntPtr]::Zero } 'Right-clicking a tab did not open its menu.'
  $items = [WinMRUI]::MenuItems($menuWindow) -join '|'
  Assert ($items -eq 'Copy File &Name|Copy Full &Path|Show in &Folder||&Reload|&Close') "The tab menu has the wrong items: $items"
  Save-Screenshot $window (Join-Path $Artifacts 'WinMR-tab-menu.png')
  [void][WinMRUI]::SendMessage($window, 0x1f, [IntPtr]::Zero, [IntPtr]::Zero)   # WM_CANCELMODE ends the menu
  Wait-Until { -not [WinMRUI]::IsWindowVisible($menuWindow) } 'The tab menu did not close.'
  [void][WinMRUI]::SendMessage($window, 0x111, [IntPtr]116, [IntPtr]::Zero)
  Assert ((Get-Clipboard -Raw) -eq $fixture) "Copy Full Path did not put the path on the clipboard: $(Get-Clipboard -Raw)"
  [void][WinMRUI]::SendMessage($window, 0x111, [IntPtr]115, [IntPtr]::Zero)
  Assert ((Get-Clipboard -Raw) -eq 'reader-fixture.md') 'Copy File Name did not put the name on the clipboard.'
  $firstText = [WinMRUI]::Text($reader)
  Assert ($firstText.Contains('Section 35')) 'Long document is incomplete.'
  [void][WinMRUI]::SendMessage($splitter, 0x100, [IntPtr]0x24, [IntPtr]::Zero)
  $width = [WinMRUI+Rect]::new()
  [void][WinMRUI]::GetWindowRect($tree, [ref]$width)
  Assert ([Math]::Abs(($width.Right - $width.Left) / $scale - 176) -lt 2) 'Minimum sidebar width failed.'
  [void][WinMRUI]::SendMessage($splitter, 0x201, [IntPtr]1, [IntPtr]::Zero)
  [void][WinMRUI]::SendMessage($splitter, 0x200, [IntPtr]1, [IntPtr]([int](140 * $scale)))
  [void][WinMRUI]::SendMessage($splitter, 0x202, [IntPtr]::Zero, [IntPtr]::Zero)
  [void][WinMRUI]::UpdateWindow($splitter)
  Assert (([WinMRUI]::CenterColor($splitter)) -eq 0x211713) 'The released divider stayed highlighted.'
  [void][WinMRUI]::GetWindowRect($tree, [ref]$width)
  Assert (($width.Right - $width.Left) / $scale -gt 300) 'Pointer resizing failed.'
  Start-Sleep -Milliseconds 300

  [void][WinMRUI]::SendMessage($window, 0x111, [IntPtr]101, [IntPtr]::Zero)
  [WinMRUI]::SetScroll($reader, 0)
  [void][WinMRUI]::SetWindowText($search, 'Needle repeated 35.')
  Assert ([WinMRUI]::SelectionVisible($reader)) 'Search selected an off-screen match without scrolling to it.'
  Assert ([WinMRUI]::Focused($search)) 'Search navigation took keyboard focus away from the query.'
  Save-Screenshot $window (Join-Path $Artifacts 'WinMR-search.png')
  $searchSet = [WinMRUI]::SetWindowText($search, 'Needle repeated')
  Assert $searchSet "Search control unavailable: handle=$search; error=$([Runtime.InteropServices.Marshal]::GetLastWin32Error())."
  $first = [WinMRUI]::Selection($reader)
  Assert ($first.Max -gt $first.Min) "Find failed: selection=$($first.Min),$($first.Max); query=$([WinMRUI]::Text($search)); contains=$(([WinMRUI]::Text($reader)).Contains('Needle repeated'))."
  [void][WinMRUI]::SendMessage($window, 0x111, [IntPtr]105, [IntPtr]::Zero)
  $second = [WinMRUI]::Selection($reader)
  Assert ($second.Min -gt $first.Min) 'Find next failed.'
  [void][WinMRUI]::SendMessage($window, 0x111, [IntPtr]106, [IntPtr]::Zero)
  Assert (([WinMRUI]::Selection($reader)).Min -eq $first.Min) 'Find previous failed.'
  [void][WinMRUI]::SendMessage($window, 0x111, [IntPtr]106, [IntPtr]::Zero)
  Assert (([WinMRUI]::Selection($reader)).Min -gt $first.Min) 'Find previous did not wrap to the final match.'
  Assert ([WinMRUI]::SelectionVisible($reader)) 'Find previous left the wrapped match off-screen.'
  [void][WinMRUI]::SendMessage($window, 0x111, [IntPtr]105, [IntPtr]::Zero)
  Assert (([WinMRUI]::Selection($reader)).Min -eq $first.Min) 'Find next did not wrap to the first match.'
  Assert ([WinMRUI]::SelectionVisible($reader)) 'Find next left the wrapped match off-screen.'
  [void][WinMRUI]::SendMessage($window, 0x111, [IntPtr]107, [IntPtr]::Zero)

  [WinMRUI]::SetScroll($reader, 600)
  $beforeReload = [WinMRUI]::Scroll($reader)
  [IO.File]::AppendAllText($fixture, "`n`nAgent updated tail.`n")
  # A UTF-8 writer interrupted halfway through a character.
  $partialWrite = [Text.Encoding]::UTF8.GetBytes('# Partial ') + [byte[]]@(0xe4, 0xb8)
  Wait-Until { ([WinMRUI]::Text($reader)).Contains('Agent updated tail.') } 'File-change reload failed.'
  $afterReload = [WinMRUI]::Scroll($reader)
  Assert ([Math]::Abs($beforeReload.Y - $afterReload.Y) -lt 10) 'Reload lost reading position.'
  [IO.File]::WriteAllBytes($fixture, $partialWrite)
  Start-Sleep -Milliseconds 1200
  Assert (([WinMRUI]::Text($reader)).Contains('Agent updated tail.')) 'A partially written file replaced the readable document.'
  [IO.File]::WriteAllText($fixture, $content + "`n`nAgent updated tail.`n`nStable agent output.`n")
  Wait-Until { ([WinMRUI]::Text($reader)).Contains('Stable agent output.') } 'Reload did not recover after a partial write.'
  Assert ([Math]::Abs(([WinMRUI]::Scroll($reader)).Y - $afterReload.Y) -lt 10) 'Partial-write recovery lost reading position.'
  # A valid but shorter version (a writer that truncates, then appends)
  # clamps the scroll; the full version must come back to the same place.
  $beforeShort = [WinMRUI]::Scroll($reader)
  [IO.File]::WriteAllText($fixture, "# Short`n")
  Wait-Until { ([WinMRUI]::Text($reader)).Length -lt 40 } 'Short intermediate version was not shown.'
  Start-Sleep -Milliseconds 1200
  [IO.File]::WriteAllText($fixture, $content + "`n`nAgent updated tail.`n`nStable agent output.`n")
  Wait-Until { ([WinMRUI]::Text($reader)).Contains('Stable agent output.') } 'Reload after a short version failed.'
  Assert ([Math]::Abs(([WinMRUI]::Scroll($reader)).Y - $beforeShort.Y) -lt 10) "A short intermediate version lost reading position: expected=$($beforeShort.Y), actual=$(([WinMRUI]::Scroll($reader)).Y)."
  if ($Sample -ne $fixture) {
    $sampleName = [IO.Path]::GetFileName($Sample)
    [WinMRUI]::Open($window, $Sample)
    Wait-Until { ([WinMRUI]::Title($window)).StartsWith($sampleName) } 'Opening through a second launch failed.'
    [IO.File]::WriteAllBytes($fixture, $partialWrite)
    [WinMRUI]::Open($window, $fixture)
    Wait-Until { ([WinMRUI]::Title($window)).StartsWith('reader-fixture.md') } 'Switching back through a second launch failed.'
    Assert (([WinMRUI]::Text($reader)).Contains('Stable agent output.')) 'Switching to a partially written tab showed the wrong document.'
    [WinMRUI]::Open($window, $Sample)
    Wait-Until { ([WinMRUI]::Title($window)).StartsWith($sampleName) } 'Opening through a second launch failed.'
    [IO.File]::WriteAllText($fixture, $content + "`n`nAgent updated tail.`n`nInactive tab updated.`n")
    [WinMRUI]::Open($window, $fixture)
    Wait-Until { ([WinMRUI]::Text($reader)).Contains('Inactive tab updated.') } 'Switching to an updated tab showed stale content.'
  }
  $duplicate = Start-Process -FilePath $executable -ArgumentList @('--profile', "`"$profile`"", "`"$fixture`"") -PassThru
  $duplicateExited = $duplicate.WaitForExit(5000)
  if (!$duplicateExited) { Stop-Process -Id $duplicate.Id }
  Assert $duplicateExited 'Second launch did not reuse the existing window.'

  $root = [WinMRUI]::SendMessage($tree, 0x110a, [IntPtr]::Zero, [IntPtr]::Zero)
  [void][WinMRUI]::SendMessage($tree, 0x1102, [IntPtr]1, $root)
  $expandedAfter = [WinMRUI]::SendMessage($tree, 0x1127, $root, [IntPtr]0x20)
  Assert (([long]$expandedAfter -band 0x20) -eq 0) 'TOC did not collapse.'
  [WinMRUI]::SetScroll($reader, 550)
  $savedScroll = [WinMRUI]::Scroll($reader)
  Close-Reader $process
  $process = $null
  $state = Join-Path $profile 'settings.ini'
  $expectedTabs = if ($Sample -eq $fixture) { 1 } else { 2 }
  Assert ([WinMRUI]::Setting($state, 'Count') -eq "$expectedTabs") 'Duplicate tab or session save failed.'
  Assert ([WinMRUI]::Setting($state, 'Collapsed0').Contains('working-notes')) 'Collapsed TOC state was not saved.'
  $process = Start-Reader -Files @()
  $window = $process.MainWindowHandle
  $reader = [WinMRUI]::GetDlgItem($window, 1)
  Wait-Until { ([WinMRUI]::Text($reader)).Contains('Agent updated tail.') } 'Session restore failed.'
  $restored = [WinMRUI]::Scroll($reader)
  Assert ([Math]::Abs($restored.Y - $savedScroll.Y) -lt 10) "Session restore lost reading position: expected=$($savedScroll.Y), actual=$($restored.Y), saved=$([WinMRUI]::Setting($state, 'Scroll0'))."
  $tree = [WinMRUI]::GetDlgItem($window, 2)
  $root = [WinMRUI]::SendMessage($tree, 0x110a, [IntPtr]::Zero, [IntPtr]::Zero)
  $expanded = [WinMRUI]::SendMessage($tree, 0x1127, $root, [IntPtr]0x20)
  Assert (([long]$expanded -band 0x20) -eq 0) 'Restored TOC unexpectedly expanded.'
  Close-Reader $process
  $process = $null

  # Tab limit: 20 tabs in two rows of ten, a tooltip per tab, a warning
  # instead of a silent drop, and a window that cannot shrink until the
  # names or the toolbar are unreadable.
  $tabsProfile = Join-Path $Artifacts 'tabs-profile'
  Remove-Item $tabsProfile -Recurse -Force -ErrorAction SilentlyContinue
  $names = 1..22 | ForEach-Object { Join-Path $Artifacts ('tab-limit-document-{0:d2}.md' -f $_) }
  for ($i = 0; $i -lt $names.Count; $i++) { [IO.File]::WriteAllText($names[$i], "# Document $($i + 1)`n`nBody $($i + 1).`n") }
  $process = Start-Reader -Files $names[0..20] -ProfileDirectory $tabsProfile
  $window = $process.MainWindowHandle
  $scale = [WinMRUI]::GetDpiForWindow($window) / 96.0
  $warning = [IntPtr]::Zero
  Wait-Until {
    $script:warning = [WinMRUI]::Owned($window, '#32770')
    $script:warning -ne [IntPtr]::Zero -and ([WinMRUI]::Title($script:warning)) -eq 'WinMR'
  } 'Opening a 21st file did not warn.'
  $message = [WinMRUI]::Text([WinMRUI]::GetDlgItem($warning, 0xffff))
  Assert ($message.Contains('up to 20') -and $message.Contains('tab-limit-document-21.md')) "Tab-limit warning text is wrong: $message"
  [void][WinMRUI]::PostMessage($warning, 0x111, [IntPtr]2, [IntPtr]::Zero)   # an MB_OK button is IDCANCEL
  Wait-Until { [WinMRUI]::Owned($window, '#32770') -eq [IntPtr]::Zero } 'Tab-limit warning did not close.'
  Wait-Until { ([WinMRUI]::Title($window)).StartsWith('tab-limit-document-20.md') } 'The 20th file is not the active tab.'
  $tips = [WinMRUI]::Owned($window, 'tooltips_class32', $false)
  Assert ($tips -ne [IntPtr]::Zero) 'Tab tooltips were not created.'
  # One tool per tab plus the text size control's.
  Wait-Until { [long][WinMRUI]::SendMessage($tips, 0x40d, [IntPtr]::Zero, [IntPtr]::Zero) -eq 21 } 'Not every tab has a tooltip.'
  [WinMRUI]::Click($window, [int](30 * $scale), [int](58 * $scale))
  Wait-Until { ([WinMRUI]::Title($window)).StartsWith('tab-limit-document-11.md') } 'The second tab row cannot be reached.'
  Save-Screenshot $window (Join-Path $Artifacts 'WinMR-two-rows.png')

  [void][WinMRUI]::SetWindowPos($window, [IntPtr]::Zero, 0, 0, 300, 300, 0x16)
  Start-Sleep -Milliseconds 300
  $client = [WinMRUI]::ClientWidth($window)
  Add-Type -AssemblyName System.Windows.Forms
  $uiFont = [Drawing.Font]::new('Segoe UI', [float](14 * $scale), [Drawing.GraphicsUnit]::Pixel)
  $fiveCharacters = [Windows.Forms.TextRenderer]::MeasureText('abcde...', $uiFont, [Drawing.Size]::Empty, [Windows.Forms.TextFormatFlags]::NoPadding).Width
  $uiFont.Dispose()
  $tabWidth = [Math]::Floor(($client - 16 * $scale) / 10) - 2 * $scale
  Assert ($client -ge 642 * $scale) "Shrinking the window hid toolbar buttons: client width $client."
  Assert ($tabWidth - 37 * $scale -ge $fiveCharacters - 4 * $scale) "Shrinking the window cut tab names below five characters: tab width $tabWidth."
  Save-Screenshot $window (Join-Path $Artifacts 'WinMR-narrowest.png')

  [WinMRUI]::Open($window, $names[21])
  Wait-Until {
    $script:warning = [WinMRUI]::Owned($window, '#32770')
    $script:warning -ne [IntPtr]::Zero
  } 'Opening a 22nd file through a second launch did not warn.'
  [void][WinMRUI]::PostMessage($warning, 0x111, [IntPtr]2, [IntPtr]::Zero)   # an MB_OK button is IDCANCEL
  Wait-Until { [WinMRUI]::Owned($window, '#32770') -eq [IntPtr]::Zero } 'Second tab-limit warning did not close.'
  [WinMRUI]::Open($window, $names[4])
  Wait-Until { ([WinMRUI]::Title($window)).StartsWith('tab-limit-document-05.md') } 'An open file could not be reselected at the limit.'
  Start-Sleep -Milliseconds 300
  Assert ([WinMRUI]::Owned($window, '#32770') -eq [IntPtr]::Zero) 'Reselecting an open file warned about the tab limit.'
  Close-Reader $process
  $process = $null
  Assert ([WinMRUI]::Setting((Join-Path $tabsProfile 'settings.ini'), 'Count') -eq '20') 'The session did not keep exactly 20 tabs.'

  # PDF: the smoke test checks rendering, zoom, the hidden Markdown UI and the
  # bookmarks in the contents; the password-protected and damaged files must
  # fail with their messages.
  $pdfData = Join-Path $PSScriptRoot 'data'
  $pdfProfile = Join-Path $Artifacts 'pdf-profile'
  foreach ($case in @(
      @{ File = 'pages.pdf'; Expect = 'PASS'; Detail = "pdf_pages=5`npdf_bookmarks=0" },
      @{ File = 'bookmarks.pdf'; Expect = 'PASS'; Detail = "pdf_pages=5`npdf_bookmarks=6" },
      @{ File = 'password.pdf'; Expect = 'FAIL'; Detail = 'password protected' },
      @{ File = 'damaged.pdf'; Expect = 'FAIL'; Detail = '' })) {
    $report = Join-Path $Artifacts ("pdf-smoke-" + $case.File + '.txt')
    $arguments = @('--profile', "`"$pdfProfile`"", '--smoke-test', '--report', "`"$report`"", "`"$(Join-Path $pdfData $case.File)`"")
    $smoke = Start-Process -FilePath $executable -ArgumentList $arguments -PassThru
    if (!$smoke.WaitForExit(60000)) { Stop-Process -Id $smoke.Id; throw "PDF smoke test hung on $($case.File)." }
    $text = Get-Content $report -Raw
    Assert ($text.StartsWith($case.Expect) -and $text.Contains($case.Detail)) "PDF smoke test of $($case.File) gave: $text"
  }
  $process = Start-Reader -Files @($fixture, (Join-Path $pdfData 'pages.pdf')) -ProfileDirectory $pdfProfile
  $window = $process.MainWindowHandle
  $scale = [WinMRUI]::GetDpiForWindow($window) / 96.0
  $reader = [WinMRUI]::GetDlgItem($window, 1)
  $tree = [WinMRUI]::GetDlgItem($window, 2)
  $pdfView = [WinMRUI]::GetDlgItem($window, 5)
  Wait-Until { ([WinMRUI]::Title($window)).StartsWith('pages.pdf') } 'The PDF tab is not active.'
  Wait-Until { [WinMRUI]::IsWindowVisible($pdfView) -and -not [WinMRUI]::IsWindowVisible($reader) -and -not [WinMRUI]::IsWindowVisible($tree) } 'The PDF view did not replace the reader and contents.'
  Start-Sleep -Milliseconds 500
  Save-Screenshot $window (Join-Path $Artifacts 'WinMR-pdf.png')
  [void][WinMRUI]::SendMessage($window, 0x111, [IntPtr]111, [IntPtr]::Zero)   # LargerCommand zooms the PDF
  [WinMRUI]::Click($window, [int](30 * $scale), [int](20 * $scale))
  Wait-Until { ([WinMRUI]::Title($window)).StartsWith('reader-fixture.md') } 'Cannot switch from the PDF to the Markdown tab.'
  Wait-Until { [WinMRUI]::IsWindowVisible($reader) -and [WinMRUI]::IsWindowVisible($tree) -and -not [WinMRUI]::IsWindowVisible($pdfView) } 'The Markdown reader and contents did not come back after the PDF.'
  Close-Reader $process
  $process = $null
  $pdfIni = Join-Path $pdfProfile 'settings.ini'
  Assert ([int]([WinMRUI]::Setting($pdfIni, 'Zoom1')) -gt 0) 'The PDF zoom was not kept for its tab.'
  Assert ([WinMRUI]::Setting($pdfIni, 'TextScale') -eq '100') 'Zooming the PDF changed the Markdown text size.'

  # EPUB: the smoke test checks the book's contents, its pictures and a link
  # within the book; protected and damaged books must fail with their messages.
  $bookProfile = Join-Path $Artifacts 'epub-profile'
  foreach ($case in @(
      @{ File = 'book.epub'; Expect = 'PASS'; Detail = "book_title=The Test Book`nbook_contents=6`nbook_contents_matched=5`nbook_pictures=2`nbook_pictures_shown=2`nbook_link=the table`nbook_link_target=A Table" },
      @{ File = 'legacy.epub'; Expect = 'PASS'; Detail = "book_title=Old Book`nbook_contents=3`nbook_contents_matched=3" },
      @{ File = 'drm.epub'; Expect = 'FAIL'; Detail = 'protected (DRM)' },
      @{ File = 'damaged.epub'; Expect = 'FAIL'; Detail = 'not an EPUB book' })) {
    $report = Join-Path $Artifacts ("epub-smoke-" + $case.File + '.txt')
    $arguments = @('--profile', "`"$bookProfile`"", '--smoke-test', '--report', "`"$report`"", "`"$(Join-Path $pdfData $case.File)`"")
    $smoke = Start-Process -FilePath $executable -ArgumentList $arguments -PassThru
    if (!$smoke.WaitForExit(60000)) { Stop-Process -Id $smoke.Id; throw "EPUB smoke test hung on $($case.File)." }
    $text = (Get-Content $report -Raw) -replace "`r`n", "`n"
    Assert ($text.StartsWith($case.Expect) -and $text.Contains($case.Detail)) "EPUB smoke test of $($case.File) gave: $text"
  }
  $process = Start-Reader -Files @((Join-Path $pdfData 'book.epub')) -ProfileDirectory $bookProfile
  $window = $process.MainWindowHandle
  $reader = [WinMRUI]::GetDlgItem($window, 1)
  $tree = [WinMRUI]::GetDlgItem($window, 2)
  Wait-Until { ([WinMRUI]::Title($window)).StartsWith('book.epub') } 'The EPUB tab is not active.'
  Wait-Until { [WinMRUI]::IsWindowVisible($reader) -and [WinMRUI]::IsWindowVisible($tree) } 'The book is not shown in the reader with its contents.'
  Start-Sleep -Milliseconds 500
  Save-Screenshot $window (Join-Path $Artifacts 'WinMR-epub.png')
  Close-Reader $process
  $process = $null

  Write-Output 'PASS: WinMR branding/About, Ayu Light/Dark switch, tabs, visible find next/previous and wraparound with search focus retained, divider release color, clean scroll margins after sidebar resize, agent-file reload, scroll preservation across a short intermediate version, single-instance opening, session/TOC restore, the 20-tab limit with warnings, two tab rows, tab tooltips, the tab right-click menu with Copy Full Path / Copy File Name, the minimum window width, and PDF tabs (render, zoom, password/damaged messages, bookmarks in the contents folded to the top level with Expand/Collapse All, Markdown UI hidden and restored), and EPUB books (contents, pictures, links within the book, DRM/damaged messages).'
  Write-Output "Screenshot and test profile: $Artifacts"
} finally {
  if ($process) {
    $process.Refresh()
    if (!$process.HasExited) { Stop-Process -Id $process.Id }
  }
}
