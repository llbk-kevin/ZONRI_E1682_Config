# Windows PowerShell 5.1 / LLVM-MinGW x64
param(
    [switch]$WithResizeTools,
    [switch]$SkipTests,
    [ValidateRange(1,64)][int]$Jobs = 6,
    [string]$BuildDir = 'build\ninja'
)
$ErrorActionPreference = 'Stop'
$project = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..')).Path
if (![IO.Path]::IsPathRooted($BuildDir)) { $BuildDir = Join-Path $project $BuildDir }
$build = [IO.Path]::GetFullPath($BuildDir)
$ninja = Join-Path $project 'build\tools\ninja.exe'
if (!(Test-Path -LiteralPath $ninja -PathType Leaf)) {
    $ninja = (Get-Command ninja.exe -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1).Source
}
if (!$ninja) {
    throw '未找到 Ninja。请先运行 powershell.exe -NoProfile -File scripts/prepare-ninja.ps1，或在当前会话提供 ninja.exe。'
}
$encoding = & $ninja -t wincodepage
if ($LASTEXITCODE -or $encoding -notmatch 'UTF-8') {
    throw "当前 Ninja 不支持 UTF-8 构建文件。请使用 scripts/prepare-ninja.ps1 准备项目内工具。$ninja"
}

$tools = if ($WithResizeTools) { 'ON' } else { 'OFF' }
$configure = @('-S',$project,'-B',$build,'-G','Ninja',"-DCMAKE_MAKE_PROGRAM:FILEPATH=$ninja",
               '-DCMAKE_CXX_COMPILER=clang++.exe','-DCMAKE_RC_COMPILER=llvm-windres.exe',
               '-DCMAKE_BUILD_TYPE=MinSizeRel','-DBUILD_TESTING=ON',"-DE1682_BUILD_RESIZE_TOOLS=$tools")
& cmake.exe @configure
if ($LASTEXITCODE) { throw "配置失败，退出码 $LASTEXITCODE" }
& cmake.exe --build $build --parallel $Jobs
if ($LASTEXITCODE) { throw "编译失败，退出码 $LASTEXITCODE" }
if (!$SkipTests) {
    & ctest.exe --test-dir $build --output-on-failure
    if ($LASTEXITCODE) { throw "测试失败，退出码 $LASTEXITCODE" }
}
& cmake.exe --build $build --target portable
if ($LASTEXITCODE) { throw "打包失败，退出码 $LASTEXITCODE" }
Write-Output "BuildDir: $build"
Write-Output "Portable: $(Join-Path $project 'dist')"
