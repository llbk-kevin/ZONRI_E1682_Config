param(
    [Parameter(Mandatory=$true)]
    [string]$DeviceIp,
    [string]$AlternateIp,
    [switch]$VerifyRangeRestore,
    [switch]$RequestElevation,
    [ValidateRange(1,65535)][int]$DevicePort = 6000,
    [string]$AdapterIp,
    [string]$DeviceMac,
    [string]$Exe
)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot "win32.ps1")
$Exe = Resolve-E1682Executable $Exe
function Check-ConnectedSearch {
    $active = Text 107
    [E1682Smoke]::Select($window,101,1)
    Click 104
    Wait-Until { (Text 104) -eq 'Stop search' -and (Find-TestEndpoint $active $DevicePort $originalMac) -ge 0 } 'Live board missing during rescan'
    Wait-Until { (Text 104) -eq 'Search' -and (Text 131) -match '254 / 254' } 'Local subnet scan did not complete' 35
    $count = [E1682Smoke]::ListCount($window)
    $matchesBoard = @(for ($i=0; $i -lt $count; ++$i) {
        if ([E1682Smoke]::ResultText($window,$i,1) -eq $originalMac) { $i }
    })
    if ((Text 131) -notmatch "Found\s+$count$" -or $matchesBoard.Count -ne 1) { throw 'Live board count differs from list' }
    Write-Output ("Connected rescan: " + (Text 131))
}
$cueErrors = [Collections.Generic.List[string]]::new()
function Check-Cue([bool]$Pending) {
    $colors = [Collections.Generic.HashSet[int]]::new()
    $until = [DateTime]::UtcNow.AddMilliseconds($(if ($Pending) {2050} else {150}))
    do {
        [void]$colors.Add([E1682Smoke]::ButtonEdge($window))
        Start-Sleep -Milliseconds 90
    } until ([DateTime]::UtcNow -ge $until)
    $animated = [E1682Smoke]::AnimatedCue()
    Write-Output ("Restart cue pending=$Pending animated=$animated colors=" + (($colors | ForEach-Object { '{0:X6}' -f $_ }) -join ','))
    if ($colors.Contains(-1) -or ($Pending -and $animated -and !($colors.Contains(0xb04c00) -and $colors.Contains(0xd78624))) -or
        ($Pending -and !$animated -and $colors.Count -ne 1) -or (!$Pending -and ($colors.Contains(0xb04c00) -or $colors.Contains(0xd78624)))) {
        $cueErrors.Add("Unexpected border for pending=$Pending")
    }
}
function Apply-Address([string]$Address) {
    if ((Text 120) -ne $originalMac) {throw 'Unexpected MAC before migration'}
    Write-Output "Staging network destination $Address"
    Field 116 $Address
    Click 122
    Wait-Until { (Text 122) -eq 'Restart to apply' } 'Network settings were not staged'
    if ((Text 107) -eq $Address) { throw 'Connection endpoint changed before restart' }
    Check-Cue $true
    $oldEndpoint = Text 107
    Click 109
    Wait-Until { (Text 109) -eq 'Connect' } 'Pending disconnect failed'
    Check-Cue $false
    Field 107 $oldEndpoint
    Click 109
    Wait-Until { (Text 122) -eq 'Restart to apply' } 'Reconnect lost staged settings'
    Check-Cue $true
    Write-Output "Restarting at $Address"
    Click 122
    Wait-Until { (Text 107) -eq $Address } 'Manual target did not switch immediately'
    Wait-Until { (Status-Part 0) -match 'verified after restart' } 'Restart verification failed' 30
    Check-Cue $false
    if ((Text 116) -ne $Address -or (Text 108) -ne (Text 117) -or (Text 120) -ne $originalMac) { throw 'Form or MAC differs after restart' }
}
$launch = @{FilePath=(Resolve-Path -LiteralPath $Exe).Path; WindowStyle='Hidden'; PassThru=$true}
if (!$RequestElevation) { $launch.ArgumentList='--standard-user' }
$app = Start-Process @launch
$window = [IntPtr]::Zero
$restoreLanguage = 500
try {
    if (!$app.WaitForInputIdle(6000)) { throw 'Window did not reach input idle' }
    $window = [E1682Smoke]::Find($app.Id)
    if ($window -eq [IntPtr]::Zero) { throw 'Main window was not created' }
    [void][E1682Smoke]::ShowWindow($window,4)
    if ((Text 109) -eq 'Connect') { throw 'Startup language must be Chinese' }
    if ([E1682Smoke]::GetMenuItemCount([E1682Smoke]::GetMenu($window)) -ne 3) { throw 'Native menu missing' }
    Click 501
    Wait-Until { (Text 109) -eq 'Connect' } 'Language menu failed'
    Set-TestAdapter $AdapterIp
    Field 103 "$DevicePort"
    Click 104
    Wait-Until { (Find-TestEndpoint $DeviceIp $DevicePort $DeviceMac) -ge 0 } 'Requested device not found' 25
    if ((Text 104) -ne 'Stop search') { throw 'First result arrived after scan had finished' }
    Write-Output "Opening discovered endpoint"
    [E1682Smoke]::ClickResult($window,(Find-TestEndpoint $DeviceIp $DevicePort $DeviceMac),$true)
    Wait-Until { (Status-Part 0) -eq 'Connected' } 'Double-click during search failed'
    if ((Text 109) -ne 'Disconnect') { throw 'Connection toggle did not switch to Disconnect' }
    if ((Text 107) -ne $DeviceIp -or (Text 108) -ne [string]$DevicePort) { throw 'Unexpected hardware target' }
    if ($DeviceMac -and (Text 120) -ne $DeviceMac) { throw 'Unexpected hardware MAC' }
    $originalValue = Text 116
    Field 116 'invalid'
    Click 122
    Wait-Until { (Status-Part 0) -match 'Check the IP' } 'Network validation error missing'
    Check-Cue $false
    Field 116 $originalValue
    $originalMac = Text 120
    Field 120 ($originalMac.ToLowerInvariant().Replace(':','-'))
    $octets = (Text 116).Split('.')
    $octets[3] = $octets[3].PadLeft(3,'0')
    Field 116 ($octets -join '.')
    if ([E1682Smoke]::IsWindowEnabled([E1682Smoke]::GetDlgItem($window,122))) {throw 'Equivalent IP or MAC marked dirty'}
    $rateValue = Text 127
    if ($rateValue -notmatch '\.') { Field 127 ($rateValue + '.0') }
    $reading = Status-Part 1
    Field 127 '62.5'
    Click 500
    Wait-Until { (Text 109) -ne 'Connect' } 'Chinese menu selection failed'
    if ((Text 127) -ne '62.5') { throw 'Language switch overwrote edit' }
    Click 501
    Wait-Until { ((Status-Part 1) -ne $reading) -and ((Status-Part 1) -match 'Last read') } 'Poll during search failed'
    if ((Text 104) -ne 'Stop search' -or (Text 131) -notmatch '/ 508') { throw 'Dual-subnet scan stopped on connect' }
    if ((Text 127) -ne '62.5') { throw 'Polling overwrote edit' }
    if (([E1682Smoke]::GetWindowLong([E1682Smoke]::GetDlgItem($window, 120), -16) -band 0x800) -ne 0) {
        throw 'MAC field must be editable after readback'
    }
    foreach ($id in 140..144) {
        if (([E1682Smoke]::GetWindowLong([E1682Smoke]::GetDlgItem($window,$id),-16) -band 0x800) -eq 0 -or (Text $id) -eq '') {
            throw 'Live read-only device details are missing'
        }
    }
    if ((Text 144) -notmatch '^[0-9]+$') { throw 'DIV readback missing' }
    [void][E1682Smoke]::Send($window,140,0x00b1,0,5)
    $selected = [E1682Smoke]::Send($window,140,0x00b0,0,0)
    $reading = Status-Part 1
    Wait-Until { (Status-Part 1) -ne $reading } 'Poll during information selection'
    if ([E1682Smoke]::Send($window,140,0x00b0,0,0) -ne $selected) { throw 'Polling changed selection' }
    Click 104
    Wait-Until { (Text 131) -match 'Stopped' } 'Scan cancellation did not preserve progress'
    if ((Text 109) -ne 'Disconnect') { throw 'Scan cancellation disconnected the board' }
    Write-Output ("Scan stopped with device still connected: " + (Text 131))
    Click 109
    Wait-Until { (Status-Part 0) -match 'Disconnected' } 'Disconnect failed'
    $padded = ($DeviceIp.Split('.')[0..2] -join '.') + '.' + $DeviceIp.Split('.')[3].PadLeft(3,'0')
    Field 107 $padded
    Click 109
    Wait-Until { (Status-Part 0) -eq 'Connected' } 'Padded manual connection failed'
    if ((Text 107) -ne $DeviceIp -or (Text 116) -ne $DeviceIp) { throw 'Canonical endpoint mismatch' }
    if ((Text 120) -ne $originalMac) {throw 'Manual connection selected another board'}
    [E1682Smoke]::Select($window,101,2)
    $prefix = if (([int]$DeviceIp.Split('.')[3] % 4) -in 1,2) {30} else {24}
    $hosts = if ($prefix -eq 30) {2} else {254}
    Field 102 "$padded/$prefix"
    Click 104
    Wait-Until { (Text 104) -eq 'Search' -and (Text 131) -match "$hosts / $hosts\s" -and
                 (Find-TestEndpoint $DeviceIp $DevicePort $originalMac) -ge 0 } 'Custom scan failed' 35
    Write-Output ("Custom scan: " + (Text 131))
    Check-ConnectedSearch
    Click 134
    Wait-Until { [E1682Smoke]::Dialog($app.Id,620) -ne [IntPtr]::Zero } 'Restore dialog did not open'
    $dlg = [E1682Smoke]::Dialog($app.Id,620)
    foreach ($id in 620..626) { if ([E1682Smoke]::Send($dlg,$id,0x00f0,0,0)) {throw 'A restore parameter was preselected'} }
    if ([E1682Smoke]::IsWindowEnabled([E1682Smoke]::GetDlgItem($dlg,1))) {throw 'Empty restore was enabled'}
    [void][E1682Smoke]::Send($dlg,635,0x00f5,0,0)
    foreach ($id in 620..626) { if (![E1682Smoke]::Send($dlg,$id,0x00f0,0,0)) {throw 'Select all skipped a field'} }
    [void][E1682Smoke]::Send($dlg,635,0x00f5,0,0)
    foreach ($id in 620..626) { if ([E1682Smoke]::Send($dlg,$id,0x00f0,0,0)) {throw 'Clear all left a field selected'} }
    [void][E1682Smoke]::Send($dlg,625,0x00f5,0,0)
    if (![E1682Smoke]::IsWindowEnabled([E1682Smoke]::GetDlgItem($dlg,1))) {throw 'Selection did not enable restore'}
    if ($VerifyRangeRestore) {
        if ([E1682Smoke]::Send($window,125,0x0147,0,0) -ne 1) {throw 'Range restore test requires the original 10 V range'}
        [E1682Smoke]::Click($dlg,1)
        Wait-Until { (Status-Part 0) -eq 'Selected settings restored' } 'Selected range was not restored'
    } else {
        [void][E1682Smoke]::PostMessage($dlg,0x0112,[IntPtr]0xF060,[IntPtr]::Zero)
    }
    Wait-Until { [E1682Smoke]::Dialog($app.Id,620) -eq [IntPtr]::Zero } 'Restore dialog did not close'
    if ($AlternateIp) {
        try {
            Apply-Address $AlternateIp
            Check-ConnectedSearch
            Click 109
            Wait-Until { (Status-Part 0) -match 'Disconnected' } 'Disconnect at new IP failed'
            $row = Find-TestEndpoint $AlternateIp $DevicePort $originalMac
            if ($row -lt 0) {throw 'Migrated result missing'}
            [E1682Smoke]::ClickResult($window,$row,$true)
            Wait-Until { (Status-Part 0) -eq 'Connected' -and (Text 107) -eq $AlternateIp } 'Result retained stale IP'
        } finally {
            if ((Text 107) -eq $AlternateIp) {
                if ((Status-Part 0) -notmatch 'Connected|verified after restart') {
                    if ((Text 109) -ne 'Connect') { Click 109 }
                    Wait-Until { (Text 109) -eq 'Connect' } 'Recovery button did not return to Connect' 25
                    Field 107 $AlternateIp
                    Click 109
                    Wait-Until { (Status-Part 0) -eq 'Connected' } 'Recovery connection to temporary address failed' 15
                }
                Apply-Address $DeviceIp
            }
        }
        Write-Output "Verified two-click migration, result selection, and restoration to $DeviceIp"
    }
    if ($cueErrors.Count) { throw ($cueErrors -join ', ') }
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
