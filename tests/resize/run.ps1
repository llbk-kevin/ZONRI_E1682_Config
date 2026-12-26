param(
    [Parameter(Mandatory=$true)][string]$BuildDir,
    [Parameter(Mandatory=$true)][string]$Results,
    [string]$Exe,
    [ValidateSet('Full','Partial','Narrow','Mixed','All')][string]$Profile = 'Full',
    [ValidateSet('Offline','Connected','Search')][string]$Mode = 'Offline',
    [string]$DeviceIp, [ValidateRange(1,65535)][int]$DevicePort = 6000, [string]$AdapterIp,
    [ValidateRange(1,10)][int]$Rounds = 1,
    [ValidatePattern('^[A-Za-z0-9_.-]+$')][string]$Label = 'app',
    [switch]$MeasureUI, [switch]$Manual, [switch]$Wpr
)
$ErrorActionPreference = 'Stop'
if (![Environment]::Is64BitProcess) {throw 'Use 64-bit Windows PowerShell.'}
if ($Mode -ne 'Offline' -and !$DeviceIp) {throw 'Connected and Search require -DeviceIp.'}
if ($MeasureUI -and $Exe) {throw '-MeasureUI runs resize_profiler.exe built from the current sources. Omit -Exe.'}
if ($Manual -and $Mode -eq 'Search') {throw 'Use controlled sizing for Search to keep the scan inside the sample.'}
if ($Wpr -and ($Rounds -ne 1 -or $Profile -eq 'All')) {throw 'Record one WPR run at a time.'}
. (Join-Path $PSScriptRoot '..\win32.ps1')
Add-Type -Path (Join-Path $PSScriptRoot 'driver.cs')
$BuildDir = (Resolve-Path -LiteralPath $BuildDir).Path
$captureExe = (Resolve-Path -LiteralPath (Join-Path $BuildDir 'resize_capture.exe')).Path
if ($MeasureUI) {$Exe = Join-Path $BuildDir 'resize_profiler.exe'}
$Exe = Resolve-E1682Executable $Exe
$folder = [IO.Directory]::CreateDirectory($Results).FullName
$profiles = if ($Profile -eq 'All') { @('Full','Partial','Narrow','Mixed') } else { @($Profile) }
$wprExe = Join-Path $env:SystemRoot 'System32\wpr.exe'

function Invoke-ResizeRun([string]$Shape, [int]$Round) {
    $prefix = Join-Path $folder "$Label-$Shape-$Mode-$Round"
    if (Get-ChildItem -LiteralPath $folder -Filter ((Split-Path -Leaf $prefix)+'.*')) {
        throw "Output already exists for $prefix. Choose another -Label or -Results."
    }
    $span = [ResizeBench]::Span($Shape)
    $ready = "$prefix.ready"
    $stop = "$prefix.stop"
    $oldLog = $env:E1682_PROFILE_CSV
    $instance = 'E1682Resize-' + [Guid]::NewGuid().ToString('N')
    $ownTrace = $false
    $window = [IntPtr]::Zero
    $app = $sampler = $null
    try {
        if ($MeasureUI) { $env:E1682_PROFILE_CSV = "$prefix.ui.csv" }
        $app = Start-Process -FilePath $Exe -WindowStyle Hidden -ArgumentList '--standard-user' -PassThru
        if (!$app.WaitForInputIdle(10000)) {throw 'No window at launch'}
        $window = [E1682Smoke]::Find($app.Id)
        if (!$window.ToInt64()) {throw 'Cannot locate test window'}
        Click 501
        [void][E1682Smoke]::ShowWindow($window,4)
        Wait-Until { (Text 109) -eq 'Connect' } 'Startup incomplete'
        Set-TestAdapter $AdapterIp
        Start-Sleep -Milliseconds 300
        if ($Mode -eq 'Connected') {
            Field 107 $DeviceIp
            Field 108 "$DevicePort"
            Click 109
        }
        if ($Wpr) {
            & $wprExe -start CPU -filemode -recordtempto $folder -instancename $instance
            if ($LASTEXITCODE) {throw 'CPU tracing requires an available WPR instance and elevated PowerShell.'}
            $ownTrace = $true
        }
        $argsList = @(('"' + $prefix + '.dxgi.csv"'), ('"' + $ready + '"'), ('"' + $stop + '"'), "$span")
        $sampler = Start-Process -FilePath $captureExe -ArgumentList $argsList -WindowStyle Hidden -PassThru
        $wait = [Diagnostics.Stopwatch]::StartNew()
        while (!(Test-Path -LiteralPath $ready)) {
            if ($wait.Elapsed.TotalSeconds -gt 8 -or $sampler.HasExited) {throw "DXGI not ready, exit $($sampler.ExitCode)"}
            Start-Sleep -Milliseconds 50
        }
        if ($Mode -eq 'Search') {
            [E1682Smoke]::Select($window,101,1)
            Field 103 "$DevicePort"
            Click 104
            Wait-Until { (Find-TestEndpoint $DeviceIp $DevicePort) -ge 0 } 'Device not found' 25
            [E1682Smoke]::ClickResult($window,(Find-TestEndpoint $DeviceIp $DevicePort),$true)
        }
        $before = ''
        if ($Mode -ne 'Offline') {
            Wait-Until { (Text 109) -eq 'Disconnect' -and (Text 116) -eq $DeviceIp -and (Text 117) -eq "$DevicePort" } 'Unexpected device'
            $before = Status-Part 1
            $draft = if ((Text 127) -eq '62.5') {'100'} else {'62.5'}
            Field 127 $draft
        }
        if ($Mode -eq 'Search' -and (Text 104) -ne 'Stop search') {throw 'Search already finished before sampling'}
        if ($Manual) { Write-Host 'Drag the lower right handle horizontally for 10-20 seconds, then release.' }
        $cpu = $app.TotalProcessorTime
        [ResizeBench]::Run($window,$Shape,$Mode,$prefix,[bool]$Manual,[bool]$MeasureUI)
        $app.Refresh()
        $elapsed = ($app.TotalProcessorTime - $cpu).TotalMilliseconds
        [IO.File]::WriteAllText($stop,'')
        if (!$sampler.WaitForExit(5000) -or $sampler.ExitCode) {throw "Capture failed, exit $($sampler.ExitCode)"}
        $after = Status-Part 1
        if ($Mode -ne 'Offline') {
            if ((Text 109) -ne 'Disconnect' -or (Text 116) -ne $DeviceIp -or (Text 127) -ne $draft -or $before -eq $after) {
                throw 'Device connection, polling, or unapplied edit did not survive the test'
            }
            if ($Mode -eq 'Search') { Wait-Until { (Text 104) -eq 'Search' } 'Search did not finish' 35 }
        }
        $record = [ordered]@{
            cpuMs=[Math]::Round($elapsed,2); peakWorkingSet=$app.PeakWorkingSet64
            sha256=(Get-FileHash -LiteralPath $Exe).Hash; ui=[bool]$MeasureUI
            pid=$app.Id; thread=[ResizeBench]::ThreadId($window)
            pollChanged=($before -and $before -ne $after); progress=(Text 131); finalButton=(Text 109)
        }
        $record | ConvertTo-Json | Set-Content -Encoding UTF8 -LiteralPath "$prefix.metadata.json"
        if ($ownTrace) {
            & $wprExe -stop "$prefix.etl" 'E1682 resize' -instancename $instance
            if ($LASTEXITCODE) {throw 'WPR could not save the trace'}
            $ownTrace=$false
            $qpc = ([IO.File]::ReadAllText("$prefix.run.csv")).Split(',')
            & (Join-Path $BuildDir 'resize_stacks.exe') "$prefix.etl" $app.Id $record.thread $qpc[1] $qpc[2] |
                Set-Content -LiteralPath "$prefix.stacks.csv" -Encoding UTF8
            if ($LASTEXITCODE) {throw 'Cannot read WPR trace'}
        }
        Write-Output "$Label $Shape $Mode $Round CPU=$($record.cpuMs)ms $($record.finalButton) $($record.progress)"
    } finally {
        $env:E1682_PROFILE_CSV = $oldLog
        if ($ownTrace) { & $wprExe -cancel -instancename $instance }
        if ($sampler -and !$sampler.HasExited) {
            [IO.File]::WriteAllText($stop,'')
            [void]$sampler.WaitForExit(5000)
        }
        if ($window -ne [IntPtr]::Zero) { [void][E1682Smoke]::PostMessage($window,0x10,[IntPtr]::Zero,[IntPtr]::Zero) }
        if ($app -and !$app.WaitForExit(8000)) { throw "Close the unresponsive benchmark process $($app.Id)" }
    }
    if ($app.ExitCode -ne 0) { throw "Application exited with $($app.ExitCode)" }
}
foreach ($shape in $profiles) {
    for ($i=1; $i -le $Rounds; ++$i) { Invoke-ResizeRun $shape $i }
}
& python.exe -X utf8 (Join-Path $PSScriptRoot 'summarize.py') $folder
if ($LASTEXITCODE) {throw 'Sample validation failed'}
