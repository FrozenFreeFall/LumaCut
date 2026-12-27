[CmdletBinding()]
param([string]$DeployDir='dist\LumaCut')
$ErrorActionPreference='Stop'
$base=Split-Path $PSScriptRoot -Parent
Push-Location $base
try {
    $csc=Join-Path $env:WINDIR 'Microsoft.NET\Framework64\v4.0.30319\csc.exe'
    if (-not (Test-Path -LiteralPath $csc)) { throw 'Missing .NET Framework C# compiler' }
    $src=(Resolve-Path -LiteralPath $DeployDir).Path
    $pack=Join-Path $base 'build\packaging'
    New-Item -ItemType Directory -Path $pack -Force | Out-Null
    $installer=Join-Path $base 'dist\LumaCut-2.2.0-Setup.exe'
    $archive=Join-Path $pack 'payload.zip'
    $options=@('/nologo','/target:winexe','/optimize+','/platform:x64','/codepage:65001',
        '/r:System.IO.Compression.dll','/r:System.IO.Compression.FileSystem.dll','/r:Microsoft.CSharp.dll','/r:System.Web.Extensions.dll',
        '/win32icon:packaging\LumaCut.ico')
    & $csc @options /define:UNINSTALL "/out:$pack\Uninstall.exe" packaging\Setup.cs
    if ($LASTEXITCODE -ne 0) {throw 'Uninstaller compilation failed'}
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $out=[System.IO.File]::Create($archive)
    $zip=[System.IO.Compression.ZipArchive]::new($out,[System.IO.Compression.ZipArchiveMode]::Create)
    try {
        $dirs=@('translations','platforms','tls','styles','networkinformation','multimedia','imageformats','iconengines','generic','whisper','licenses')
        $files=Get-ChildItem -LiteralPath $src -File | Where-Object {
            $_.Name -in @('LumaCut.exe','LumaCut-CLI.exe','README.md','LICENSE','LumaCut-Windows.png','THIRD_PARTY.md',
                'CLI.md','SKILL.md','schema.json','ffmpeg.exe','ffprobe.exe') -or
            $_.Name -match '^(Qt6\w+|D3Dcompiler_47|libgcc_s_seh-1|libstdc\+\+-6|libwinpthread-1|avcodec-\d+|avformat-\d+|avutil-\d+|swresample-\d+|swscale-\d+)\.dll$'
        }
        $files+=Get-ChildItem -LiteralPath (Join-Path $src 'examples') -File | Where-Object { $_.Extension -in '.json','.csv' }
        foreach ($guide in @('docs\guide.html','docs\practice\title-card.mp4','docs\practice\first-light.srt','docs\practice\result.mp4')) {
            $files+=Get-Item -LiteralPath (Join-Path $src $guide)
        }
        $files+=Get-ChildItem -LiteralPath (Join-Path $src 'docs\images') -Filter '*.png' -File
        foreach($dir in $dirs) {
            $sub=Join-Path $src $dir
            if (Test-Path -LiteralPath $sub) {
                $files+=Get-ChildItem -LiteralPath $sub -File | Where-Object {
                    ($dir -eq 'licenses' -and $_.Extension -eq '.txt') -or $_.Extension -in @('.dll','.qm') -or $_.Name -in @('ggml-tiny.bin','whisper-cli.exe','license-model.txt','whisper-cli-license.txt')
                }
            }
        }
        foreach ($file in $files) {
            if ($file.Attributes -band [IO.FileAttributes]::ReparsePoint) {throw "Unexpected file link $file"}
            $entry=$file.FullName.Substring($src.Length+1).Replace('\','/')
            [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile($zip,$file.FullName,$entry,[IO.Compression.CompressionLevel]::Fastest)
        }
        [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile($zip,"$pack\Uninstall.exe",'Uninstall.exe')
    } finally { $zip.Dispose(); $out.Dispose() }
    & $csc @options "/resource:$archive,payload.zip" "/out:$installer" packaging\Setup.cs
    if ($LASTEXITCODE -ne 0) {throw 'Setup compilation failed'}
    $check=Start-Process -FilePath $installer -ArgumentList '--verify' -WindowStyle Hidden -Wait -PassThru
    if ($check.ExitCode -ne 0) { throw 'Installer extraction, editor startup or CLI capabilities check failed' }
    Write-Output "Validated $installer"
} finally {Pop-Location}
