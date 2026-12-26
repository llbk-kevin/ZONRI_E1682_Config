param(
    [int]$Rounds = 5,
    [Parameter(Mandatory=$true)]
    [string]$DeviceIp,
    [ValidateRange(1,65535)][int]$DevicePort = 6000,
    [string]$AdapterIp,
    [string]$Exe
)
$ErrorActionPreference='Stop'
[Console]::OutputEncoding = [Text.UTF8Encoding]::new($false)
. (Join-Path $PSScriptRoot 'win32.ps1')
$Exe = Resolve-E1682Executable $Exe
$timer=[Diagnostics.Stopwatch]::new()
$key='HKCU:\Software\E1682Config'
$previous=@{}
foreach ($name in 'ScanWorkers','ScanIntervalMs') {
    $previous[$name]=[Microsoft.Win32.Registry]::GetValue("HKEY_CURRENT_USER\Software\E1682Config", $name, $null)
}
$app=Start-Process -FilePath (Resolve-Path -LiteralPath $Exe).Path -ArgumentList '--standard-user' -WindowStyle Hidden -PassThru
$window=[IntPtr]::Zero
try {
    if (!$app.WaitForInputIdle(8000)) {throw 'Application did not reach idle'}
    $window=[E1682Smoke]::Find($app.Id)
    Click 501
    Wait-Until {(Text 109) -eq 'Connect'} 'English menu'
    Set-TestAdapter $AdapterIp
    Field 103 "$DevicePort"
    [E1682Smoke]::Select($window,101,1)
    for ($round=1; $round -le $Rounds; $round++) {
        foreach ($preset in @(@(16,42),@(48,14))) {
            Click 502
            Wait-Until {[E1682Smoke]::Dialog($app.Id,612) -ne [IntPtr]::Zero} 'Search settings'
            $dlg=[E1682Smoke]::Dialog($app.Id,612)
            [E1682Smoke]::Write($dlg,612,[string]$preset[0])
            [E1682Smoke]::Write($dlg,613,[string]$preset[1])
            [E1682Smoke]::Click($dlg,1)
            Wait-Until {[E1682Smoke]::Dialog($app.Id,612) -eq [IntPtr]::Zero} 'Save settings'
            $first=$null
            $lastRead=''
            $lastTime=$null
            $gaps=@()
            $latency=@()
            $connected=$false
            $timer.Restart()
            Click 104
            do {
                $before=$timer.Elapsed.TotalMilliseconds
                $button=Text 104
                $elapsed=$timer.Elapsed.TotalMilliseconds
                $latency+=($elapsed-$before)
                if ($null -eq $first -and $button -eq 'Stop search') {
                    $row=Find-TestEndpoint $DeviceIp $DevicePort
                    if ($row -ge 0) {
                        $first=$elapsed
                        [E1682Smoke]::ClickResult($window,$row,$true)
                    }
                }
                if ((Status-Part 0) -eq 'Connected' -and (Text 107) -eq $DeviceIp) {
                    $connected=$true
                    $stamp=Status-Part 1
                    if ($stamp -ne $lastRead) {
                        if ($null -ne $lastTime) {$gaps+=($elapsed-$lastTime)}
                        $lastRead=$stamp
                        $lastTime=$elapsed
                    }
                }
                if ($button -eq 'Search' -and $null -ne $first) {break}
                if ($elapsed -gt 40000) {throw "Search timed out: $(Text 131) / $(Status-Part 0)"}
                Start-Sleep -Milliseconds 15
            } while ($true)
            if (!$connected -or !$gaps.Count -or (Text 131) -notmatch '254 / 254') {throw "Missing connection, poll or full scan: $(Text 131)"}
            $sorted=@($latency|Sort-Object)
            [pscustomobject]@{Round=$round;Workers=$preset[0];IntervalMs=$preset[1];ScanMs=[math]::Round($elapsed,1);
                FoundMs=[math]::Round($first,1);UiP95Ms=[math]::Round($sorted[[math]::Ceiling($sorted.Count*.95)-1],2);
                MaxPollMs=[math]::Round(($gaps|Measure-Object -Maximum).Maximum,1)} | ConvertTo-Json -Compress
            Click 109
            Wait-Until {(Status-Part 0) -match 'Disconnected'} 'Disconnect'
            Start-Sleep -Milliseconds 700
        }
    }
} finally {
    if ($window -ne [IntPtr]::Zero) {[void][E1682Smoke]::PostMessage($window,0x10,[IntPtr]::Zero,[IntPtr]::Zero)}
    if (!$app.WaitForExit(3000)) {Stop-Process -Id $app.Id}
    $app.Dispose()
    foreach ($name in $previous.Keys) {
        if ($null -eq $previous[$name]) {Remove-ItemProperty $key $name -ErrorAction SilentlyContinue}
        else {Set-ItemProperty $key $name $previous[$name]}
    }
}
