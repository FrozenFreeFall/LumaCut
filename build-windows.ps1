[CmdletBinding()]
param(
    [string]$QtRoot = $env:QTDIR,
    [string]$MingwBin,
    [string]$FFmpegBin,
    [string]$BuildDir = "build/windows",
    [switch]$SkipTests,
    [switch]$NoDeploy,
    [switch]$BuildSetup,
    [string]$WhisperDir,
    [string]$DeployDir = "dist\LumaCut"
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
    if (-not $env:QT_QPA_FONTDIR) { $env:QT_QPA_FONTDIR = Join-Path $env:WINDIR "Fonts" }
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
        $version = & $ffmpeg -version | Select-Object -First 1
        if ($version -match 'version n?(\d+)\.(\d+)' -and [version]"$($Matches[1]).$($Matches[2])" -lt [version]"7.1") {
            throw "LumaCut composition requires FFmpeg 7.1 or later (found $version)."
        }
        $encoders = & $ffmpeg -hide_banner -encoders
        if (-not ($encoders -match '\blibx264\b')) {
            Write-Warning "No libx264 encoder. Select a compatible hardware encoder or provide a different -FFmpegBin."
        }
        $dest = (New-Item -ItemType Directory -Path $DeployDir -Force).FullName
        Copy-Item -LiteralPath "$BuildDir\LumaCut.exe","$BuildDir\LumaCut-CLI.exe" -Destination $dest -Force
        Invoke-BuildStep "$qtBin\windeployqt.exe" @("--release", "--compiler-runtime", "--translations", "zh_CN",
            "$dest\LumaCut.exe", "$dest\LumaCut-CLI.exe")
        # Optional fallback for hosts that explicitly request QT_QPA_PLATFORM=offscreen.
        Copy-Item -LiteralPath "$QtRoot\plugins\platforms\qoffscreen.dll" -Destination "$dest\platforms" -Force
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
        if ($WhisperDir) {
            $source = (Resolve-Path -LiteralPath $WhisperDir).Path
            if (-not (Test-Path -LiteralPath "$source\whisper-cli.exe")) {
                throw "whisper-cli.exe missing in $source"
            }
            $speech = Join-Path $dest "whisper"
            New-Item -ItemType Directory -Force -Path $speech | Out-Null
            if ($source -ne $speech) {
                Get-ChildItem -LiteralPath $source -File |
                    Where-Object { $_.Extension -in ".bin", ".dll", ".txt" -or $_.Name -eq "whisper-cli.exe" } |
                    Copy-Item -Destination $speech -Force
            }
        }
        Copy-Item -LiteralPath "README.md","LICENSE","LumaCut-Windows.png","THIRD_PARTY.md","CLI.md","SKILL.md","schema.json" -Destination $dest -Force
        # Keep the offline manual, real UI screenshots and exercise together with README.md.
        $guideDir = Join-Path $dest "docs"
        $imageDir = Join-Path $guideDir "images"
        $practiceDir = Join-Path $guideDir "practice"
        New-Item -ItemType Directory -Path $imageDir,$practiceDir -Force | Out-Null
        Copy-Item -LiteralPath "docs\guide.html" -Destination $guideDir -Force
        Get-ChildItem -LiteralPath "docs\images" -File -Filter "*.png" | Copy-Item -Destination $imageDir -Force
        Copy-Item -LiteralPath "docs\practice\title-card.mp4","docs\practice\first-light.srt","docs\practice\result.mp4" -Destination $practiceDir -Force
        $exampleDir = Join-Path $dest "examples"
        New-Item -ItemType Directory -Path $exampleDir -Force | Out-Null
        Get-ChildItem -LiteralPath "examples" -File | Where-Object { $_.Extension -in ".json",".csv" } | Copy-Item -Destination $exampleDir -Force
        $licenseDir = Join-Path $dest "licenses"
        New-Item -ItemType Directory -Path $licenseDir -Force | Out-Null
        Get-ChildItem -LiteralPath "packaging\licenses" -Filter "*.txt" -File | Copy-Item -Destination $licenseDir -Force
        if ($BuildSetup) { & "$PSScriptRoot\packaging\build-setup.ps1" -DeployDir $dest }
        Write-Host "Ready: $dest\LumaCut.exe"
        Write-Host "Ready: $dest\LumaCut-CLI.exe"
    }
}
finally {
    Pop-Location
    $env:PATH = $oldPath
}
