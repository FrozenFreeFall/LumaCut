[CmdletBinding()]
param(
    [string]$QtRoot = $env:QTDIR,
    [string]$MingwBin,
    [string]$FFmpegBin,
    [string]$BuildDir = "build/windows",
    [switch]$SkipTests,
    [switch]$NoDeploy
)

$ErrorActionPreference = "Stop"
$oldPath = $env:PATH
Push-Location $PSScriptRoot

function Invoke-BuildStep([string]$Tool, [string[]]$Arguments) {
    & $Tool @Arguments
    if ($LASTEXITCODE -ne 0) { throw "$Tool failed with exit code $LASTEXITCODE" }
}

try {
    if (-not $QtRoot) { throw "Set QTDIR or provide -QtRoot (e.g. C:\Qt\6.8.3\mingw_64)." }
    $QtRoot = (Resolve-Path -LiteralPath $QtRoot).Path
    $qtBin = Join-Path $QtRoot "bin"
    if (-not (Test-Path -LiteralPath "$qtBin\Qt6MultimediaWidgets.dll")) {
        throw "Qt Multimedia Widgets is missing from $qtBin"
    }
    if ($MingwBin) {
        $MingwBin = (Resolve-Path -LiteralPath $MingwBin).Path
        $env:PATH = "$MingwBin;$env:PATH"
    }
    if ($FFmpegBin) {
        $FFmpegBin = (Resolve-Path -LiteralPath $FFmpegBin).Path
        $env:PATH = "$FFmpegBin;$env:PATH"
    }
    $env:PATH = "$qtBin;$env:PATH"
    $configure = @("-S", ".", "-B", $BuildDir, "-G", "Ninja",
        "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_PREFIX_PATH=$QtRoot")
    if ((Split-Path $QtRoot -Leaf) -match "mingw" -or $MingwBin) {
        $cxx = (Get-Command g++.exe -CommandType Application | Select-Object -First 1).Source
        $configure += "-DCMAKE_CXX_COMPILER=$cxx"
    } else {
        $cxx = (Get-Command cl.exe -CommandType Application | Select-Object -First 1).Source
        $configure += "-DCMAKE_CXX_COMPILER=$cxx"
    }
    if ($SkipTests) { $configure += "-DBUILD_TESTING=OFF" }
    else { $configure += "-DBUILD_TESTING=ON" }
    Invoke-BuildStep "cmake.exe" $configure
    Invoke-BuildStep "cmake.exe" @("--build", $BuildDir, "--parallel", "6")
    if (-not $SkipTests) {
        Invoke-BuildStep "ctest.exe" @("--test-dir", $BuildDir, "--output-on-failure")
    }
    if (-not $NoDeploy) {
        $ffmpeg = (Get-Command ffmpeg.exe -CommandType Application | Select-Object -First 1).Source
        $ffprobe = (Get-Command ffprobe.exe -CommandType Application | Select-Object -First 1).Source
        $encoders = & $ffmpeg -hide_banner -encoders
        if (-not ($encoders -match '\blibx264\b')) {
            Write-Warning "No libx264 encoder. Select a compatible hardware encoder or provide a different -FFmpegBin."
        }
        $dest = Join-Path $PSScriptRoot "dist\LumaCut"
        New-Item -ItemType Directory -Path $dest -Force | Out-Null
        Copy-Item -LiteralPath "$BuildDir\LumaCut.exe" -Destination $dest -Force
        Invoke-BuildStep "$qtBin\windeployqt.exe" @("--release", "--compiler-runtime", "--translations", "zh_CN", "$dest\LumaCut.exe")
        foreach ($tool in @($ffmpeg, $ffprobe)) {
            if ((Split-Path $tool -Parent) -ne $dest) {
                Copy-Item -LiteralPath $tool -Destination $dest -Force
            }
        }
        if ($cxx -match 'g\+\+\.exe$') {
            foreach ($dll in @("libgcc_s_seh-1.dll", "libwinpthread-1.dll", "libstdc++-6.dll")) {
                Copy-Item -LiteralPath (Join-Path (Split-Path $cxx -Parent) $dll) -Destination $dest -Force
            }
        }
        Write-Host "Ready: $dest\LumaCut.exe"
    }
}
finally {
    Pop-Location
    $env:PATH = $oldPath
}
