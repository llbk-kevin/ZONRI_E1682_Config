# 只在当前项目内准备 Ninja。可用 -Archive 指定已下载的同版官方压缩包。
param([string]$Archive)
$ErrorActionPreference = 'Stop'
$version = '1.13.2'
$url = "https://github.com/ninja-build/ninja/releases/download/v$version/ninja-win.zip"
$archiveHash = '07fc8261b42b20e71d1720b39068c2e14ffcee6396b76fb7a795fb460b78dc65'
$exeHash = 'e52a7ad9538d9618c67a0bd777964e2eec8a30f68b810a2f6adce1f2daf847b8'
$dir = [IO.Directory]::CreateDirectory((Join-Path $PSScriptRoot '..\build\tools')).FullName
$exe = Join-Path $dir 'ninja.exe'
if (Test-Path -LiteralPath $exe) {
    if ((Get-FileHash -LiteralPath $exe -Algorithm SHA256).Hash -ne $exeHash) {
        throw "项目内已有另一个 ninja.exe，未覆盖。请核对 $exe"
    }
    Write-Output "Ninja $version  $exe"
    return
}

$work = [IO.Directory]::CreateDirectory((Join-Path $dir ([guid]::NewGuid().ToString('N')))).FullName
$download = Join-Path $work 'ninja-win.zip'
$staged = Join-Path $work 'ninja.exe'
try {
    if (!$Archive) {
        Invoke-WebRequest -Uri $url -OutFile $download -UseBasicParsing
        $Archive = $download
    }
    $zip = (Resolve-Path -LiteralPath $Archive).Path
    if ((Get-FileHash -LiteralPath $zip -Algorithm SHA256).Hash -ne $archiveHash) {
        throw "Ninja 压缩包校验失败。请使用 $url"
    }
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $package = [IO.Compression.ZipFile]::OpenRead($zip)
    try {
        [IO.Compression.ZipFileExtensions]::ExtractToFile($package.GetEntry('ninja.exe'),$staged)
    } finally { $package.Dispose() }
    if ((Get-FileHash -LiteralPath $staged -Algorithm SHA256).Hash -ne $exeHash) {
        throw 'Ninja 可执行文件校验失败。'
    }
    Move-Item -LiteralPath $staged -Destination $exe
    Write-Output "Ninja $version  $exe"
} finally {
    foreach ($path in $download,$staged) {
        if (Test-Path -LiteralPath $path -PathType Leaf) { Remove-Item -LiteralPath $path }
    }
    [IO.Directory]::Delete($work)
}
