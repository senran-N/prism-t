param(
    [string]$Version = "0.1.0",
    [switch]$SkipBuild,
    [switch]$SkipInstaller
)

$ErrorActionPreference = "Stop"

$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$DistDir = Join-Path $RepoRoot "dist"
$StageDir = Join-Path $DistDir "stage"
$BuildDir = Join-Path $RepoRoot "desktop\build"
$IconScript = Join-Path $RepoRoot "scripts\generate_app_icon.py"
$IssFile = Join-Path $RepoRoot "packaging\windows\prism-t.iss"

function Find-VcVars64 {
    $candidates = @(
        "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat",
        "C:\Program Files\Microsoft Visual Studio\2022\Professional\VC\Auxiliary\Build\vcvars64.bat",
        "C:\Program Files\Microsoft Visual Studio\2022\Enterprise\VC\Auxiliary\Build\vcvars64.bat",
        "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
    )
    foreach ($c in $candidates) {
        if (Test-Path $c) { return $c }
    }
    $vswhere = "C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe"
    if (Test-Path $vswhere) {
        $installPath = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath 2>$null
        if ($installPath) {
            $vc = Join-Path $installPath "VC\Auxiliary\Build\vcvars64.bat"
            if (Test-Path $vc) { return $vc }
        }
    }
    throw "Could not locate Visual Studio vcvars64.bat"
}

function Find-MsvcCrtDir {
    $roots = @(
        "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Redist\MSVC",
        "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Redist\MSVC",
        "C:\Program Files\Microsoft Visual Studio\2022\Professional\VC\Redist\MSVC",
        "C:\Program Files\Microsoft Visual Studio\2022\Enterprise\VC\Redist\MSVC"
    )
    foreach ($root in $roots) {
        if (-not (Test-Path $root)) { continue }
        $hit = Get-ChildItem -Path $root -Recurse -Filter "vcruntime140.dll" -ErrorAction SilentlyContinue |
            Where-Object { $_.DirectoryName -match "\\x64\\Microsoft\.VC\d+\.CRT$" -and $_.DirectoryName -notmatch "onecore" } |
            Sort-Object FullName -Descending |
            Select-Object -First 1
        if ($hit) { return $hit.DirectoryName }
    }
    return $null
}

function Find-Iscc {
    $candidates = @(
        (Join-Path $env:LOCALAPPDATA "Programs\Inno Setup 7\ISCC.exe"),
        (Join-Path $env:LOCALAPPDATA "Programs\Inno Setup 6\ISCC.exe"),
        "C:\Program Files (x86)\Inno Setup 7\ISCC.exe",
        "C:\Program Files (x86)\Inno Setup 6\ISCC.exe",
        "C:\Program Files\Inno Setup 7\ISCC.exe",
        "C:\Program Files\Inno Setup 6\ISCC.exe"
    )
    foreach ($c in $candidates) {
        if ($c -and (Test-Path $c)) { return $c }
    }
    $cmd = Get-Command iscc -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }
    return $null
}

function Find-UvExe {
    $cmd = Get-Command uv -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }
    $fallback = Join-Path $env:USERPROFILE ".local\bin\uv.exe"
    if (Test-Path $fallback) { return $fallback }
    throw "Could not locate uv.exe for bundling into runtime/"
}

Write-Host "[Prism-T Release] Building Prism-T v$Version" -ForegroundColor Cyan

# 1. Regenerate brand icon & embedded RGBA header if Python + Pillow available.
$venvPy = Join-Path $RepoRoot "engine\.venv\Scripts\python.exe"
if ((Test-Path $IconScript) -and (Test-Path $venvPy)) {
    Write-Host "[1/5] Generating application icons..." -ForegroundColor Cyan
    & $venvPy $IconScript
    if ($LASTEXITCODE -ne 0) { throw "generate_app_icon.py failed" }
}

if (-not $SkipBuild) {
    # 2. Build pure Go control plane (prismtd.exe) with version ldflags.
    Write-Host "[2/5] Building prismtd.exe (CGO_ENABLED=0, v$Version)..." -ForegroundColor Cyan
    Push-Location $RepoRoot
    try {
        $env:CGO_ENABLED = "0"
        $ldflags = "-s -w -X prism-t/internal/version.Version=$Version"
        go build -ldflags="$ldflags" -o (Join-Path $RepoRoot "prismtd.exe") ./cmd/prismtd
        if ($LASTEXITCODE -ne 0) { throw "go build failed with exit code $LASTEXITCODE" }
    } finally {
        Pop-Location
    }

    # 3. Build C++20 native GUI desktop client (Prism-T.exe) in Release mode.
    Write-Host "[3/5] Building Prism-T.exe (CMake + Ninja Release)..." -ForegroundColor Cyan
    $vcvars = Find-VcVars64
    $cmdLine = "call `"$vcvars`" >nul && cmake -S `"$RepoRoot\desktop`" -B `"$BuildDir`" -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON && cmake --build `"$BuildDir`" --target prismt-desktop"
    & cmd.exe /c $cmdLine
    if ($LASTEXITCODE -ne 0) { throw "Desktop CMake/Ninja build failed with exit code $LASTEXITCODE" }
}

$DesktopExe = Join-Path $BuildDir "Prism-T.exe"
$SdlDll = Join-Path $BuildDir "SDL3.dll"
$DaemonExe = Join-Path $RepoRoot "prismtd.exe"

if (-not (Test-Path $DesktopExe)) { throw "Missing desktop binary: $DesktopExe" }
if (-not (Test-Path $SdlDll)) { throw "Missing SDL3.dll: $SdlDll" }
if (-not (Test-Path $DaemonExe)) { throw "Missing prismtd.exe: $DaemonExe" }

# 4. Stage clean distribution directory.
Write-Host "[4/5] Staging release layout in $StageDir..." -ForegroundColor Cyan
if (Test-Path $StageDir) {
    Remove-Item -Path $StageDir -Recurse -Force
}
New-Item -ItemType Directory -Path $StageDir -Force | Out-Null
New-Item -ItemType Directory -Path (Join-Path $StageDir "runtime") -Force | Out-Null
New-Item -ItemType Directory -Path (Join-Path $StageDir "engine") -Force | Out-Null

Copy-Item -Path $DesktopExe -Destination (Join-Path $StageDir "Prism-T.exe") -Force
Copy-Item -Path $SdlDll -Destination (Join-Path $StageDir "SDL3.dll") -Force
Copy-Item -Path $DaemonExe -Destination (Join-Path $StageDir "prismtd.exe") -Force
Copy-Item -Path (Join-Path $RepoRoot "LICENSE") -Destination (Join-Path $StageDir "LICENSE") -Force
Copy-Item -Path (Join-Path $RepoRoot "README.md") -Destination (Join-Path $StageDir "README.md") -Force

# App-local MSVC C++ runtime DLLs so fresh Windows machines run without extra redists.
$crtDir = Find-MsvcCrtDir
if ($crtDir) {
    foreach ($dll in @("msvcp140.dll", "vcruntime140.dll", "vcruntime140_1.dll")) {
        $src = Join-Path $crtDir $dll
        if (Test-Path $src) {
            Copy-Item -Path $src -Destination (Join-Path $StageDir $dll) -Force
        }
    }
    Write-Host "  Bundled MSVC CRT DLLs from $crtDir" -ForegroundColor DarkGray
} else {
    Write-Warning "MSVC CRT redistributable DLLs not found; target machines may require VC++ 2022 Redistributable."
}

# Bundle standalone uv.exe for zero-prerequisite Python runtime setup on end-user machines.
$uvExe = Find-UvExe
Copy-Item -Path $uvExe -Destination (Join-Path $StageDir "runtime\uv.exe") -Force

# Copy clean Python engine sources (no .venv, no caches, no tests).
$engineSrc = Join-Path $RepoRoot "engine"
Copy-Item -Path (Join-Path $engineSrc "pyproject.toml") -Destination (Join-Path $StageDir "engine\pyproject.toml") -Force
$pkgSrc = Join-Path $engineSrc "prism_t_engine"
$pkgDst = Join-Path $StageDir "engine\prism_t_engine"
Copy-Item -Path $pkgSrc -Destination $pkgDst -Recurse -Force
Get-ChildItem -Path $pkgDst -Recurse -Directory -Filter "__pycache__" -ErrorAction SilentlyContinue | Remove-Item -Recurse -Force
Get-ChildItem -Path $pkgDst -Recurse -File -Filter "*.pyc" -ErrorAction SilentlyContinue | Remove-Item -Force

# Build portable ZIP archive.
$PortableZip = Join-Path $DistDir "Prism-T-$Version-win64-portable.zip"
if (Test-Path $PortableZip) { Remove-Item -Path $PortableZip -Force }
Compress-Archive -Path (Join-Path $StageDir "*") -DestinationPath $PortableZip -CompressionLevel Optimal
Write-Host "  Portable archive: $PortableZip" -ForegroundColor Green

# 5. Compile Windows Setup installer via Inno Setup.
$SetupExe = Join-Path $DistDir "Prism-T-$Version-Setup.exe"
if (-not $SkipInstaller) {
    $iscc = Find-Iscc
    if (-not $iscc) {
        throw "Inno Setup compiler (ISCC.exe) not found. Install Inno Setup 7 or pass -SkipInstaller."
    }
    Write-Host "[5/5] Compiling installer with $iscc..." -ForegroundColor Cyan
    & $iscc "/DMyAppVersion=$Version" "/DStageDir=$StageDir" "/DOutputDirPath=$DistDir" $IssFile
    if ($LASTEXITCODE -ne 0) { throw "ISCC failed with exit code $LASTEXITCODE" }
    Write-Host "  Windows Installer: $SetupExe" -ForegroundColor Green
}

# Generate SHA256SUMS.txt for release artifacts.
$artifacts = @()
if (Test-Path $SetupExe) { $artifacts += Get-Item $SetupExe }
if (Test-Path $PortableZip) { $artifacts += Get-Item $PortableZip }
$sumLines = foreach ($a in $artifacts) {
    $hash = (Get-FileHash -Path $a.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
    "$hash  $($a.Name)"
}
$SumFile = Join-Path $DistDir "SHA256SUMS.txt"
Set-Content -Path $SumFile -Value $sumLines -Encoding UTF8
Write-Host "  Checksums: $SumFile" -ForegroundColor Green
Get-Content $SumFile
