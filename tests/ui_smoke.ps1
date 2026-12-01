param(
    [string]$DeviceIp = '192.168.0.22',
    [string]$AlternateIp,
    [int]$DevicePort = 6000,
    [string]$Exe = (Join-Path $PSScriptRoot '..\dist\E1682Config.exe')
)
$ErrorActionPreference = 'Stop'
Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
using System.Text;

public static class E1682Smoke {
    public delegate bool WindowCallback(IntPtr window, IntPtr data);
    [DllImport("user32.dll")] public static extern bool EnumWindows(WindowCallback callback, IntPtr data);
    [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr window, out uint processId);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern int GetClassName(IntPtr window, StringBuilder text, int count);
    [DllImport("user32.dll")] public static extern IntPtr GetDlgItem(IntPtr parent, int id);
    [DllImport("user32.dll")] public static extern int GetWindowLong(IntPtr window, int index);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern IntPtr SendMessage(IntPtr window, uint message, IntPtr wparam, StringBuilder text);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern bool PostMessage(IntPtr window, uint message, IntPtr wparam, IntPtr lparam);
    public static IntPtr Find(int process) {
        IntPtr result = IntPtr.Zero;
        EnumWindows(delegate(IntPtr window, IntPtr data) {
            uint owner;
            GetWindowThreadProcessId(window, out owner);
            if (owner != process) return true;
            StringBuilder name = new StringBuilder(80);
            GetClassName(window, name, name.Capacity);
            if (name.ToString() != "E1682ConfigWindow") return true;
            result = window;
            return false;
        }, IntPtr.Zero);
        return result;
    }
    public static string Read(IntPtr parent, int id) {
        StringBuilder text = new StringBuilder(1024);
        SendMessage(GetDlgItem(parent, id), 0x000D, (IntPtr)text.Capacity, text);
        return text.ToString();
    }
    public static void Write(IntPtr parent, int id, string text) {
        SendMessage(GetDlgItem(parent, id), 0x000C, IntPtr.Zero, new StringBuilder(text));
    }
    [DllImport("user32.dll", EntryPoint="SendMessageW")] static extern IntPtr Msg(IntPtr window, uint message, IntPtr wparam, IntPtr lparam);
    public static int ListCount(IntPtr parent) {
        return (int)Msg(GetDlgItem(parent,106),0x1004,IntPtr.Zero,IntPtr.Zero);
    }
    public static void DoubleClickFirst(IntPtr parent) {
        IntPtr list = GetDlgItem(parent,106);
        // LVM_GETITEMPOSITION is a pointer-based message. Mouse hit-testing instead
        // uses the actual list header height in this process-independent smoke test.
        var header=Msg(list,0x101F,IntPtr.Zero,IntPtr.Zero);
        Rect rect;
        GetWindowRect(header,out rect);
        int y=rect.bottom-rect.top+6;
        var at=(IntPtr)((y<<16)|20);
        PostMessage(list,0x0201,(IntPtr)1,at);
        PostMessage(list,0x0202,IntPtr.Zero,at);
        PostMessage(list,0x0203,(IntPtr)1,at);
        PostMessage(list,0x0202,IntPtr.Zero,at);
    }
    [StructLayout(LayoutKind.Sequential)] struct Rect { public int left,top,right,bottom; }
    [DllImport("user32.dll")] static extern bool GetWindowRect(IntPtr window,out Rect rect);
    public static void Click(IntPtr parent, int id) {
        PostMessage(parent, 0x0111, (IntPtr)id, GetDlgItem(parent, id));
    }
}
'@
function Wait-Until([scriptblock]$Condition, [string]$Description, [int]$Seconds = 8) {
    $deadline = [DateTime]::UtcNow.AddSeconds($Seconds)
    do {
        if (& $Condition) { return }
        Start-Sleep -Milliseconds 60
    } until ([DateTime]::UtcNow -ge $deadline)
    throw "$Description; status=$([E1682Smoke]::Read($window, 112)); scan=$([E1682Smoke]::Read($window, 131))"
}
function Click([int]$Id) { [E1682Smoke]::Click($window, $Id) }
function Text([int]$Id) { [E1682Smoke]::Read($window, $Id) }
function Field([int]$Id, [string]$Value) { [E1682Smoke]::Write($window, $Id, $Value) }
function Apply-Address([string]$Address) {
    Write-Output "Staging network destination $Address"
    Field 116 $Address
    Click 122
    Wait-Until { (Text 122) -eq 'Restart to apply' } 'Network settings were not staged'
    if ((Text 107) -eq $Address) { throw 'Connection endpoint changed before restart' }
    Write-Output "Restarting at $Address"
    Click 122
    Wait-Until { (Text 107) -eq $Address } 'Manual target did not switch immediately'
    Wait-Until { (Text 112) -match 'verified after restart' } 'Restart verification failed' 30
    if ((Text 116) -ne $Address -or (Text 108) -ne (Text 117)) { throw 'Form and connection endpoint differ' }
}
$app = Start-Process -FilePath (Resolve-Path -LiteralPath $Exe).Path -WindowStyle Hidden -PassThru
$window = [IntPtr]::Zero
$restoreLanguage = 500
try {
    if (!$app.WaitForInputIdle(6000)) { throw 'Window did not reach input idle' }
    $window = [E1682Smoke]::Find($app.Id)
    if ($window -eq [IntPtr]::Zero) { throw 'Main window was not created' }
    if ((Text 109) -eq 'Connect') { $restoreLanguage = 501 }
    Click 501
    Wait-Until { (Text 109) -eq 'Connect' } 'Language menu failed'
    Click 104
    Wait-Until { [E1682Smoke]::ListCount($window) -gt 0 } 'No device found' 25
    if ((Text 104) -ne 'Stop search') { throw 'First result arrived after scan had finished' }
    Write-Output "Opening discovered endpoint"
    [E1682Smoke]::DoubleClickFirst($window)
    Wait-Until { (Text 112) -eq 'Connected' } 'Double-click during search failed'
    if ((Text 107) -ne $DeviceIp -or (Text 108) -ne [string]$DevicePort) { throw 'Unexpected hardware target' }
    $reading = Text 114
    Field 127 '62.5'
    Click 500
    Wait-Until { (Text 109) -ne 'Connect' } 'Chinese menu selection failed'
    if ((Text 127) -ne '62.5') { throw 'Language switch overwrote edit' }
    Click 501
    Wait-Until { ((Text 114) -ne $reading) -and ((Text 114) -match 'Last read') } 'Poll during search failed'
    if ((Text 104) -ne 'Stop search' -or (Text 131) -notmatch '/ 508') { throw 'Dual-subnet scan stopped on connect' }
    if ((Text 127) -ne '62.5') { throw 'Polling overwrote edit' }
    if (([E1682Smoke]::GetWindowLong([E1682Smoke]::GetDlgItem($window, 120), -16) -band 0x800) -eq 0) {
        throw 'MAC field is editable by default'
    }
    Click 104
    Wait-Until { (Text 131) -match 'Stopped' } 'Scan cancellation did not preserve progress'
    if ((Text 112) -ne 'Connected') { throw 'Scan cancellation disconnected the board' }
    Write-Output ("Scan stopped with device still connected: " + (Text 131))
    Click 110
    Wait-Until { (Text 112) -match 'Disconnected' } 'Disconnect failed'
    $padded = ($DeviceIp.Split('.')[0..2] -join '.') + '.' + $DeviceIp.Split('.')[3].PadLeft(3,'0')
    Field 107 $padded
    Click 109
    Wait-Until { (Text 112) -eq 'Connected' } 'Padded manual connection failed'
    if ((Text 107) -ne $DeviceIp -or (Text 116) -ne $DeviceIp) { throw 'Canonical endpoint mismatch' }
    if ($AlternateIp) {
        try {
            Apply-Address $AlternateIp
            Click 110
            Wait-Until { (Text 112) -match 'Disconnected' } 'Disconnect at new IP failed'
            [E1682Smoke]::DoubleClickFirst($window)
            Wait-Until { (Text 112) -eq 'Connected' -and (Text 107) -eq $AlternateIp } 'Result retained stale IP'
        } finally {
            if ((Text 107) -eq $AlternateIp) {
                if ((Text 112) -notmatch 'Connected|verified after restart') {
                    Click 110
                    Start-Sleep -Milliseconds 900
                    Field 107 $AlternateIp
                    Click 109
                    Wait-Until { (Text 112) -eq 'Connected' } 'Recovery connection to temporary address failed' 15
                }
                Apply-Address $DeviceIp
            }
        }
        Write-Output "Verified two-click migration, result selection, and restoration to $DeviceIp"
    }
    Write-Output 'Win32 discovery, concurrent connection, language switch, dirty fields and decimal parsing passed'
}
finally {
    if ($window -ne [IntPtr]::Zero) {
        Click $restoreLanguage
        [void][E1682Smoke]::PostMessage($window, 0x0010, [IntPtr]::Zero, [IntPtr]::Zero)
    }
    if (!$app.WaitForExit(4000)) { Stop-Process -Id $app.Id }
    $app.Dispose()
}
