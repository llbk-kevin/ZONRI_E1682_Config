param(
    [ValidateSet('Granted','Declined','Standard')]
    [string]$Expected = 'Standard',
    [string]$Exe
)
$ErrorActionPreference = 'Stop'
[Console]::OutputEncoding = [Text.UTF8Encoding]::new($false)
. (Join-Path $PSScriptRoot 'win32.ps1')
$Exe = Resolve-E1682Executable $Exe
function IPv4-Addresses {
    @(Get-NetIPAddress -AddressFamily IPv4 | Where-Object { $_.AddressState -eq 'Preferred' } |
        ForEach-Object { "$($_.InterfaceIndex)/$($_.IPAddress)" } | Sort-Object)
}
$before = IPv4-Addresses
$launch = @{FilePath=(Resolve-Path -LiteralPath $Exe).Path; WindowStyle='Hidden'; PassThru=$true}
if ($Expected -eq 'Standard') { $launch.ArgumentList='--standard-user' }
$app = Start-Process @launch
$window = [IntPtr]::Zero
try {
    Wait-Until { [E1682Smoke]::Find($app.Id) -ne [IntPtr]::Zero } 'Main window after startup permission decision' 110
    $window=[E1682Smoke]::Find($app.Id)
    Click 501
    Wait-Until { (Text 109) -eq 'Connect' } 'Language'
    Click 104
    Wait-Until { (Text 104) -eq 'Stop search' } 'Start recommended search'
    Wait-Until { (Text 104) -eq 'Search' } 'Finish recommended search' 50
    $count = Text 131
    $note = Status-Part 2
    if ($Expected -eq 'Granted') {
        if ($count -notmatch '508 / 508' -or $note) {throw "Elevated scan: $count / $note"}
    } elseif ($count -notmatch '254 / 508' -or $note -notmatch '192.168.1.0/24.*administrator' -or
        $note -notmatch 'Native discovery unavailable; used TCP search') {
        throw "Partial scan: $count / $note"
    }
    if (([E1682Smoke]::GetWindowLong([E1682Smoke]::GetDlgItem($window,130),-16) -band 0x10000000) -ne 0 -or
        ([E1682Smoke]::GetWindowLong([E1682Smoke]::GetDlgItem($window,136),-16) -band 0x10000000) -eq 0) {
        throw 'Terminal progress is still animated'
    }
    Wait-Until { !(Compare-Object $before (IPv4-Addresses)) } 'Temporary IPv4 cleanup'
    Write-Output "$Expected | $count | $note | original IPv4 addresses verified"
} finally {
    if ($window -ne [IntPtr]::Zero) { [void][E1682Smoke]::PostMessage($window,16,[IntPtr]::Zero,[IntPtr]::Zero) }
    if (!$app.WaitForExit(3000)) { Stop-Process -Id $app.Id }
    $app.Dispose()
}
