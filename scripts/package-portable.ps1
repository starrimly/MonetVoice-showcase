param(
    [switch]$SkipBuild,
    [switch]$NoShortcut,
    [switch]$IncludeVoiceModels
)

$ErrorActionPreference = "Stop"
$ProjectRoot = Split-Path -Parent $PSScriptRoot
$BuildDir = Join-Path $ProjectRoot "build-release"
$DistDir = Join-Path $ProjectRoot "dist\MonetVoice-Portable"

if (-not $SkipBuild) {
    Write-Host "[MonetVoice] Building Release executable..." -ForegroundColor Cyan
    cmd /c "`"$(Join-Path $ProjectRoot 'scripts\build.cmd')`""
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}

$packageExe = Join-Path $DistDir 'MonetVoice.exe'
$running = Get-Process -Name 'MonetVoice' -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq $packageExe }
if ($running) {
    throw 'Close the portable MonetVoice instance before updating its files.'
}
# Refresh the managed files in place, preserving user files and other processes.
New-Item -ItemType Directory -Path $DistDir -Force | Out-Null

Write-Host "[MonetVoice] Assembling portable package in $DistDir ..." -ForegroundColor Cyan
Copy-Item -Path (Join-Path $BuildDir "MonetVoice.exe") -Destination $DistDir -Force

# Copy deployed Qt6 runtime DLLs and plugin directories (skipping CMake/Ninja build artifacts)
Get-ChildItem -Path $BuildDir -Filter "*.dll" | ForEach-Object {
    Copy-Item -Path $_.FullName -Destination $DistDir -Force
}
foreach ($sub in @("platforms", "multimedia", "styles", "tls", "imageformats", "iconengines", "networkinformation", "generic")) {
    $srcSub = Join-Path $BuildDir $sub
    if (Test-Path $srcSub) {
        Copy-Item -LiteralPath $srcSub -Destination $DistDir -Recurse -Force
    }
}

# Bundle the application code. The external GPT-SoVITS runtime and weights are shared.
$DistBackend = Join-Path $DistDir "backend"
New-Item -ItemType Directory -Path $DistBackend -Force | Out-Null
Copy-Item -Path (Join-Path $ProjectRoot "backend\*.py") -Destination $DistBackend -Force
Copy-Item -Path (Join-Path $ProjectRoot "LICENSE") -Destination $DistDir -Force
Copy-Item -Path (Join-Path $ProjectRoot "README.md") -Destination $DistDir -Force

foreach ($name in @("sdk", "scripts")) {
    New-Item -ItemType Directory -Path (Join-Path $DistDir $name) -Force | Out-Null
}
Copy-Item -Path (Join-Path $ProjectRoot "sdk\*.py") -Destination (Join-Path $DistDir "sdk") -Force
foreach ($name in @("provider_train.py", "install_voice_models.py", "bench_stream.py", "provider_benchmark.py", "verify_realtime.py", "verify_v2.py", "compare_decode.py", "verify_prosody.py", "verify_languages.py", "verify_conversation.py", "bench_startup.py", "verify_pressure.py", "bench_style.py", "verify_gaps.py")) {
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot $name) -Destination (Join-Path $DistDir "scripts") -Force
}
foreach ($check in @("DeviceCheck.exe", "LiveConversationCheck.exe")) {
    if (Test-Path -LiteralPath (Join-Path $BuildDir $check)) {
        Copy-Item -LiteralPath (Join-Path $BuildDir $check) -Destination $DistDir -Force
    }
}
if ($IncludeVoiceModels) {
    $targetModels = Join-Path $DistDir "models"
    New-Item -ItemType Directory -Path $targetModels -Force | Out-Null
    foreach ($model in @("runtime", "sherpa-onnx-streaming-zipformer-zh-int8-2025-06-30", "kokoro-int8-multi-lang-v1_1")) {
        $srcModel = Join-Path (Join-Path $ProjectRoot "models") $model
        if (-not (Test-Path -LiteralPath $srcModel)) { throw "Install local model first: $model" }
        Copy-Item -LiteralPath $srcModel -Destination $targetModels -Recurse -Force
    }
}

if (-not $NoShortcut) {
    $Desktop = [Environment]::GetFolderPath("Desktop")
    $ShortcutPath = Join-Path $Desktop "MonetVoice.lnk"
    $WshShell = New-Object -ComObject WScript.Shell
    $Shortcut = $WshShell.CreateShortcut($ShortcutPath)
    $Shortcut.TargetPath = Join-Path $DistDir "MonetVoice.exe"
    $Shortcut.WorkingDirectory = $DistDir
    $Shortcut.IconLocation = (Join-Path $DistDir "MonetVoice.exe") + ",0"
    $Shortcut.Description = "MonetVoice - Realtime Speech Studio"
    $Shortcut.Save()
    Write-Host "[MonetVoice] Desktop shortcut created: $ShortcutPath" -ForegroundColor Green
}

Write-Host "[MonetVoice] Portable package ready: $DistDir\MonetVoice.exe" -ForegroundColor Green
