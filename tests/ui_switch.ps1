param(
    [Parameter(Mandatory=$true)]
    [string[]]$ExpectedMac,
    [string]$Exe,
    [int]$DevicePort = 6000
)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'win32.ps1')
$Exe = Resolve-E1682Executable $Exe

function Require([bool]$Condition, [string]$Message) {
    if (!$Condition) { throw $Message }
}
function Result([int]$Index, [int]$Column) {
    [E1682Smoke]::ResultText($window,$Index,$Column)
}
function Open-Result([int]$Index, [switch]$Keyboard, [switch]$WhileScanning) {
    $mac = Result $Index 1
    $endpoint = Result $Index 0
    Require ($mac -match '^(?:[0-9A-F]{2}:){5}[0-9A-F]{2}$') "Missing MAC in row $Index"
    [E1682Smoke]::ClickResult($window,$Index,!$Keyboard)
    if ($Keyboard) {
        Wait-Until { [E1682Smoke]::SelectedResult($window) -eq $Index } 'List selection for keyboard switch'
        Require ((Text 120) -ne $mac) 'Single click switched the board'
        [void][E1682Smoke]::Send($window,106,0x100,13,0)
        [void][E1682Smoke]::Send($window,106,0x101,13,0)
    }
    Wait-Until { (Status-Part 0) -eq 'Connected' -and (Text 120) -eq $mac } "Wrong device after selecting row $Index" 16
    Require (((Text 107)+':'+(Text 108)) -eq $endpoint) 'Connection box disagrees with selected result'
    if (!$WhileScanning -and $endpoint.StartsWith('192.168.1.250:')) {
        Require ((Status-Part 3) -eq 'MAC-directed TCP') 'Shared IP did not use MAC targeting'
    }
    Write-Output "Selected $Index | $endpoint | $mac | $(Status-Part 3)"
}

$app = Start-Process -FilePath $Exe -WindowStyle Hidden -PassThru
$window = [IntPtr]::Zero
try {
    Wait-Until { ($script:window = [E1682Smoke]::Find($app.Id)) -ne [IntPtr]::Zero } 'Application did not start' 32
    [void][E1682Smoke]::ShowWindow($window,4)
    Click 501
    Wait-Until { (Text 109) -eq 'Connect' } 'English menu'
    Field 103 ([string]$DevicePort)
    [E1682Smoke]::Select($window,101,0)
    Click 104
    Wait-Until { (Text 104) -eq 'Stop search' -and [E1682Smoke]::ListCount($window) -ge 1 } 'No results during recommended search' 30
    Open-Result 0 -WhileScanning
    Wait-Until { (Text 104) -eq 'Search' } 'Recommended search did not finish' 50
    Click 109
    Wait-Until { (Text 109) -eq 'Connect' } 'Disconnect before full shared-IP search'
    for ($attempt=1; $attempt -le 3; ++$attempt) {
        Click 104
        Wait-Until { (Text 104) -eq 'Stop search' } 'Full shared-IP search did not start'
        Wait-Until { (Text 104) -eq 'Search' } 'Full shared-IP search did not finish' 50
        $count = [E1682Smoke]::ListCount($window)
        $scanSummary = Text 131
        Write-Output ("Scan $attempt | $scanSummary | " + (Status-Part 2))
        if ($scanSummary -match '508 / 508' -and $count -ge $ExpectedMac.Count) { break }
        Start-Sleep -Milliseconds 1000
    }
    Require ($scanSummary -match '508 / 508' -and $count -ge $ExpectedMac.Count) "Unexpected scan result: $scanSummary"
    $rows = @(for ($i=0; $i -lt $count; ++$i) {
        [pscustomobject]@{ Index=$i; Mac=(Result $i 1); Endpoint=(Result $i 0) }
    })
    foreach ($mac in $ExpectedMac) {
        Require (@($rows | Where-Object Mac -eq $mac).Count -eq 1) "Missing or duplicate board $mac"
    }
    Open-Result 0
    $firstMac = Text 120
    $readback = Status-Part 1
    [E1682Smoke]::ClickResult($window,0,$true)
    Start-Sleep -Milliseconds 130
    Require ((Text 109) -eq 'Disconnect' -and (Text 120) -eq $firstMac) 'Opening the active result reconnected or disconnected it'
    Wait-Until { (Status-Part 1) -ne $readback } 'Readback stopped after double-clicking active row'

    $other = @($rows | Where-Object Mac -ne $firstMac)[0]
    foreach ($id in @(116,127,125)) {
        $prior = Text $id
        if ($id -eq 125) {
            $previousIndex = [E1682Smoke]::Send($window,125,0x147,0,0)
            [E1682Smoke]::Select($window,125,(1-$previousIndex))
        } elseif ($id -eq 116) {
            Field $id '192.168.0.199'
        } else {
            Field $id $(if ($prior -eq '62.5') {'50'} else {'62.5'})
        }
        [E1682Smoke]::ClickResult($window,$other.Index,$true)
        Wait-Until { (Status-Part 0) -match 'Apply the current device' } "Switch not blocked for field $id"
        Require ((Text $id) -ne $prior -and (Text 120) -eq $firstMac -and (Text 109) -eq 'Disconnect') "Switch lost the connection or edited value of field $id"
        if ($id -eq 125) { [E1682Smoke]::Select($window,125,$previousIndex) } else { Field $id $prior }
    }
    Open-Result $other.Index -Keyboard
    foreach ($row in $rows) {
        if ($ExpectedMac -contains $row.Mac -and (Text 120) -ne $row.Mac) { Open-Result $row.Index }
    }
    Require ([E1682Smoke]::ListCount($window) -eq $count) 'Switching changed the result list'
    Write-Output "PASS: scan, same-row activation, pending edits, keyboard, and all requested MACs"
} finally {
    if ($window -ne [IntPtr]::Zero) { [void][E1682Smoke]::PostMessage($window,0x10,[IntPtr]::Zero,[IntPtr]::Zero) }
    if (!$app.WaitForExit(10000)) { Stop-Process -Id $app.Id -Force -ErrorAction SilentlyContinue }
}
