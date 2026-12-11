# Accessibility and automation check for the shipped EXE.
#
# What this verifies, and why each part matters:
#
#   1. ACCESSIBILITY TREE COMPLETENESS -- every workspace button, page action and form field
#      must be reachable by an accessible name. This is a requirement in its own right (keyboard
#      operation, focus visibility) and it is what makes any name-based automation possible.
#   2. ACTIVATION MAP -- for a pure-UI control (the theme toggle) activation must work; for a
#      control that asks the host for a folder dialog it currently does not complete. The script
#      reports both so the difference is documented from a live run rather than from memory.
#   3. LIVENESS AFTER A STALL -- IsHungAppWindow and SendMessageTimeout(WM_NULL) distinguish "the
#      UI thread is stuck" from "the answer never came back".
#
# It drives controls by accessible NAME only. It never synthesises a mouse click, so it can be
# run unattended and it cannot damage a window it does not own.
#
# Usage:
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools/check-accessibility.ps1 -Exe <exe>
#
# ASCII-only, UTF-8 BOM (Windows PowerShell 5.1 would otherwise mis-decode Chinese literals used
# to match control names).
param(
    [Parameter(Mandatory = $true)][string]$Exe,
    [int]$WaitSeconds = 6
)

$ErrorActionPreference = 'Stop'

Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
using System.Text;
public class CcsA11y {
  [DllImport("user32.dll")] public static extern bool SetProcessDpiAwarenessContext(IntPtr c);
  [DllImport("user32.dll")] public static extern bool EnumChildWindows(IntPtr p, EnumProc cb, IntPtr l);
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern int GetClassName(IntPtr h, StringBuilder s, int m);
  [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h, uint m, IntPtr w, IntPtr l);
  [DllImport("user32.dll")] public static extern bool IsHungAppWindow(IntPtr h);
  [DllImport("user32.dll")] public static extern IntPtr SendMessageTimeout(IntPtr h, uint m, IntPtr w, IntPtr l, uint f, uint t, out IntPtr r);
  public delegate bool EnumProc(IntPtr h, IntPtr l);

  public static IntPtr FindChild(IntPtr parent, string cls) {
    IntPtr found = IntPtr.Zero;
    EnumChildWindows(parent, delegate(IntPtr h, IntPtr l) {
      StringBuilder sb = new StringBuilder(256);
      GetClassName(h, sb, 256);
      if (sb.ToString() == cls) { found = h; return false; }
      return true;
    }, IntPtr.Zero);
    return found;
  }

  public static bool Responds(IntPtr hwnd, uint ms) {
    IntPtr result;
    IntPtr ok = SendMessageTimeout(hwnd, 0x0000, IntPtr.Zero, IntPtr.Zero, 0x0002, ms, out result);
    return ok != IntPtr.Zero;
  }
}
'@

# Per-monitor-v2 awareness: without it, UIA rectangles and the cursor disagree on a scaled
# display, and a "did the click land" check becomes meaningless.
[void][CcsA11y]::SetProcessDpiAwarenessContext([IntPtr](-4))

Add-Type -AssemblyName UIAutomationClient, UIAutomationTypes

$UIA = [System.Windows.Automation.AutomationElement]
$Scope = [System.Windows.Automation.TreeScope]
$CT = [System.Windows.Automation.ControlType]

$findings = New-Object System.Collections.Generic.List[string]
function Pass([string]$what) { $findings.Add("PASS  $what"); Write-Host "  PASS  $what" }
function Fail([string]$what) { $findings.Add("FAIL  $what"); Write-Host "  FAIL  $what" }
function Info([string]$what) { $findings.Add("INFO  $what"); Write-Host "  INFO  $what" }

$process = Start-Process -FilePath $Exe -PassThru
Start-Sleep -Seconds $WaitSeconds

$condition = New-Object System.Windows.Automation.PropertyCondition($UIA::ProcessIdProperty, $process.Id)
$app = $null
foreach ($window in $UIA::RootElement.FindAll($Scope::Children, $condition)) {
    if ($window.Current.ClassName -eq 'ComicCollageStudioNativeWindow') { $app = $window }
}
if ($null -eq $app) {
    Write-Host 'ERROR: the application window is not reachable through UI Automation'
    try { $process.Kill() } catch { }
    exit 2
}
$hwnd = [IntPtr]$app.Current.NativeWindowHandle

# ---------------------------------------------------------------- 1. tree completeness
$buttonCondition = New-Object System.Windows.Automation.PropertyCondition($UIA::ControlTypeProperty, $CT::Button)
$names = @()
foreach ($button in $app.FindAll($Scope::Descendants, $buttonCondition)) {
    if (-not $button.Current.IsOffscreen -and $button.Current.Name -ne '') { $names += $button.Current.Name }
}
$missing = @()
foreach ($index in 1..8) {
    $prefix = '{0:D2}' -f $index
    if (-not ($names | Where-Object { $_ -like "$prefix *" })) { $missing += $prefix }
}
if ($missing.Count -eq 0) {
    Pass 'all eight workspace buttons expose an accessible name'
} else {
    Fail ("workspace buttons without an accessible name: " + ($missing -join ', '))
}
if ($names -match '选择原稿目录') { Pass 'page actions expose accessible names (选择原稿目录 found)' }
else { Fail 'page actions are missing accessible names' }

# ---------------------------------------------------------------- 2. activation map
function Activate-ByKey([string]$name) {
    $list = New-Object System.Collections.Generic.List[System.Windows.Automation.Condition]
    $list.Add((New-Object System.Windows.Automation.PropertyCondition($UIA::NameProperty, $name)))
    $list.Add((New-Object System.Windows.Automation.PropertyCondition($UIA::ControlTypeProperty, $CT::Button)))
    $cond = New-Object System.Windows.Automation.AndCondition($list.ToArray())
    foreach ($candidate in $app.FindAll($Scope::Descendants, $cond)) {
        if (-not $candidate.Current.IsOffscreen) { return $candidate }
    }
    return $null
}

$render = [CcsA11y]::FindChild($hwnd, 'Chrome_RenderWidgetHostHWND')
Info ("WebView2 render child present: " + ($render -ne [IntPtr]::Zero))

# A pure-UI control: the theme toggle. Keyboard activation must work here.
$theme = Activate-ByKey '深色主题'
$themeWorked = $false
if ($null -ne $theme) {
    $theme.SetFocus()
    Start-Sleep -Milliseconds 400
    [void][CcsA11y]::PostMessage($render, 0x0100, [IntPtr]0x20, [IntPtr]0)
    Start-Sleep -Milliseconds 90
    [void][CcsA11y]::PostMessage($render, 0x0101, [IntPtr]0x20, [IntPtr]0)
    Start-Sleep -Milliseconds 900
    # The label flips when the theme changes.
    $flipped = Activate-ByKey '浅色主题'
    $themeWorked = ($null -ne $flipped)
    if ($themeWorked) { Pass 'keyboard activation works for a pure-UI control (theme toggle flipped)' }
    else { Fail 'keyboard activation did not change the theme toggle' }
} else {
    Info 'theme toggle not found; skipping the pure-UI activation check'
}

# A host-dialog control: the folder picker. Known to stall on this build.
$folder = Activate-ByKey '选择原稿目录'
if ($null -ne $folder) {
    $folder.SetFocus()
    Start-Sleep -Milliseconds 400
    [void][CcsA11y]::PostMessage($render, 0x0100, [IntPtr]0x20, [IntPtr]0)
    Start-Sleep -Milliseconds 90
    [void][CcsA11y]::PostMessage($render, 0x0101, [IntPtr]0x20, [IntPtr]0)
    Start-Sleep -Seconds 4

    $dialogs = 0
    foreach ($window in $UIA::RootElement.FindAll($Scope::Children, $condition)) {
        if ($window.Current.ClassName -eq '#32770') { $dialogs++ }
    }
    if ($dialogs -gt 0) {
        Pass 'keyboard activation opened the folder picker'
    } else {
        Fail ('keyboard activation of 选择原稿目录 produced no folder picker; ' +
              'see docs/ACCESSIBILITY_ACTIVATION_FINDING.md')
    }

    # ------------------------------------------------------------ 3. liveness
    $hung = [CcsA11y]::IsHungAppWindow($hwnd)
    $responds = [CcsA11y]::Responds($hwnd, 1500)
    Info ("after the stalled activation: hung=$hung respondsToWM_NULL=$responds")
    if (-not $hung -and $responds) {
        Info 'the UI thread is alive; the dialog answer never came back (not a classic deadlock)'
    } else {
        Info 'the UI thread stopped responding (classic hang)'
    }
} else {
    Info 'folder button not found on the active page'
}

$findings | Set-Content -LiteralPath (Join-Path $env:TEMP 'ccs-accessibility.txt') -Encoding utf8
try { $process.Kill() } catch { }

$failures = ($findings | Where-Object { $_ -like 'FAIL*' }).Count
if ($failures -eq 0) {
    Write-Host ''
    Write-Host 'ACCESSIBILITY_OK'
    exit 0
}
Write-Host ''
Write-Host ("ACCESSIBILITY_FINDINGS: {0} failure(s); details in %TEMP%\ccs-accessibility.txt" -f $failures)
exit 1
