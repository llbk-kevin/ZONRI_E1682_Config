# Windows PowerShell 5.1 / LLVM-MinGW. No persistent mappings or global code page changes.
param(
    [switch]$WithResizeTools,
    [switch]$SkipTests,
    [ValidateRange(1,64)][int]$Jobs = 6
)
$ErrorActionPreference = 'Stop'
$project = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..')).Path
$source = $project
$mapped = $null
$folder = 'build/native'
try {
    # mingw32-make can misinterpret non-ASCII prerequisites written by CMake.
    # Separate caches by letter so an occupied drive cannot redirect a previous build.
    if ($project -match '[^\x00-\x7f]') {
        $used = [Environment]::GetLogicalDrives()
        foreach ($code in 90..68) {
            $letter = [char]$code
            $drive = "$letter" + ':'
            if ($used -contains "$drive\") { continue }
            & subst.exe $drive $project
            if ($LASTEXITCODE -ne 0) { continue }
            $mapped = $drive
            $source = "$drive/"
            $folder = "build/native-$letter"
            break
        }
        if (!$mapped) { throw 'No free drive letter. Place the checkout in an ASCII path.' }
    }
    $build = $source.TrimEnd('\','/') + '/' + $folder
    $tools = if ($WithResizeTools) { 'ON' } else { 'OFF' }
    $configure = @('-S',$source,'-B',$build,'-G','MinGW Makefiles','-DCMAKE_CXX_COMPILER=clang++.exe',
                   '-DCMAKE_RC_COMPILER=llvm-windres.exe','-DCMAKE_BUILD_TYPE=MinSizeRel',"-DE1682_BUILD_RESIZE_TOOLS=$tools")
    & cmake.exe @configure
    if ($LASTEXITCODE) { throw "Configure failed ($LASTEXITCODE)" }
    & cmake.exe --build $build --parallel $Jobs
    if ($LASTEXITCODE) { throw "Build failed ($LASTEXITCODE)" }
    if (!$SkipTests) {
        & ctest.exe --test-dir $build --output-on-failure
        if ($LASTEXITCODE) { throw "Tests failed ($LASTEXITCODE)" }
    }
    & cmake.exe --build $build --target portable
    if ($LASTEXITCODE) { throw "Packaging failed ($LASTEXITCODE)" }
    Write-Output "BuildDir: $(Join-Path $project $folder)"
    Write-Output "Portable: $(Join-Path $project 'dist')"
} finally {
    if ($mapped) {
        & subst.exe $mapped /D
        if ($LASTEXITCODE) { throw "Cannot release temporary mapping $mapped" }
    }
}
