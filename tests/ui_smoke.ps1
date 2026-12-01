param(
    [string]$DeviceIp = '192.168.0.22',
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
    public static void Click(IntPtr parent, int id) {
        PostMessage(parent, 0x0111, (IntPtr)id, GetDlgItem(parent, id));
    }
}
'@
$app = Start-Process -FilePath (Resolve-Path -LiteralPath $Exe).Path -WindowStyle Hidden -PassThru
$window = [IntPtr]::Zero
try {
    if (!$app.WaitForInputIdle(6000)) { throw 'Window did not reach input idle' }
    $window = [E1682Smoke]::Find($app.Id)
    if ($window -eq [IntPtr]::Zero) { throw 'Main window was not created' }
    [E1682Smoke]::Write($window, 107, $DeviceIp)
    [E1682Smoke]::Write($window, 108, [string]$DevicePort)
    [E1682Smoke]::Click($window, 109)
    $end = [DateTime]::UtcNow.AddSeconds(6)
    do {
        Start-Sleep -Milliseconds 100
        $reading = [E1682Smoke]::Read($window, 114)
    } until ($reading -match 'Read \d\d:\d\d:\d\d' -or [DateTime]::UtcNow -ge $end)
    if ($reading -notmatch 'Read \d\d:\d\d:\d\d') { throw 'Board readback was not rendered' }
    if (([E1682Smoke]::GetWindowLong([E1682Smoke]::GetDlgItem($window, 120), -16) -band 0x800) -eq 0) {
        throw 'MAC field is editable by default'
    }
    [E1682Smoke]::Write($window, 127, '62.5')
    Start-Sleep -Milliseconds 1650
    if ([E1682Smoke]::Read($window, 114) -eq $reading) { throw 'Periodic reading did not refresh' }
    if ([E1682Smoke]::Read($window, 127) -ne '62.5') { throw 'Periodic reading overwrote the sampled-rate edit' }
    [E1682Smoke]::Click($window, 110)
    Start-Sleep -Milliseconds 350
    if ([E1682Smoke]::Read($window, 112) -notmatch 'Disconnected') { throw 'Disconnected state was not shown' }
    Write-Output 'Win32 UI startup, real readback, periodic refresh, retained edit, MAC lock and disconnect passed'
}
finally {
    if ($window -ne [IntPtr]::Zero) { [void][E1682Smoke]::PostMessage($window, 0x0010, [IntPtr]::Zero, [IntPtr]::Zero) }
    if (!$app.WaitForExit(4000)) { Stop-Process -Id $app.Id }
    $app.Dispose()
}
