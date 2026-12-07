param(
    [string]$ListenAddr = "127.0.0.1:3090",
    [switch]$SkipDaemon,
    [Parameter(ValueFromRemainingArguments = $true)]
    [string[]]$StudioArgs
)

$ErrorActionPreference = "Stop"

$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$DaemonExe = Join-Path $RepoRoot "prismtd.exe"
$DesktopExe = Join-Path $RepoRoot "desktop\build\Prism-T.exe"
if (-not (Test-Path $DesktopExe)) {
    $LegacyDesktopExe = Join-Path $RepoRoot "desktop\build\prismt-desktop.exe"
    if (Test-Path $LegacyDesktopExe) {
        $DesktopExe = $LegacyDesktopExe
    }
}
$ServerUrl = "http://$ListenAddr"
$HealthUrl = "$ServerUrl/api/v1/health"

function Test-PrismDaemon {
    try {
        $resp = Invoke-WebRequest -Uri $HealthUrl -UseBasicParsing -TimeoutSec 2 -ErrorAction Stop
        return ($resp.StatusCode -ge 200 -and $resp.StatusCode -lt 300)
    } catch {
        return $false
    }
}

$IsDemoOnly = ($StudioArgs -contains "--demo")

if (-not $SkipDaemon -and -not $IsDemoOnly) {
    if (-not (Test-Path $DaemonExe)) {
        Write-Host "[Prism-T] Building prismtd.exe (CGO_ENABLED=0)..." -ForegroundColor Cyan
        Push-Location $RepoRoot
        try {
            $env:CGO_ENABLED = "0"
            go build -o $DaemonExe ./cmd/prismtd
            if ($LASTEXITCODE -ne 0) {
                throw "go build failed with exit code $LASTEXITCODE"
            }
        } finally {
            Pop-Location
        }
    }

    if (-not (Test-PrismDaemon)) {
        Write-Host "[Prism-T] Starting prismtd.exe serve --listen $ListenAddr..." -ForegroundColor Cyan
        Start-Process -FilePath $DaemonExe `
            -ArgumentList @("serve", "--listen", $ListenAddr) `
            -WorkingDirectory $RepoRoot `
            -WindowStyle Hidden | Out-Null

        $ready = $false
        for ($i = 0; $i -lt 30; $i++) {
            Start-Sleep -Milliseconds 500
            if (Test-PrismDaemon) {
                $ready = $true
                break
            }
        }
        if ($ready) {
            Write-Host "[Prism-T] prismtd online at $ServerUrl" -ForegroundColor Green
        } else {
            Write-Warning "[Prism-T] prismtd did not report ready within 15s; launching Studio anyway (auto-reconnect active)."
        }
    } else {
        Write-Host "[Prism-T] prismtd already listening at $ServerUrl" -ForegroundColor Green
    }
}

if (-not (Test-Path $DesktopExe)) {
    Write-Error "[Prism-T] Native studio binary not found: $DesktopExe`nBuild it with CMake + Ninja inside desktop\build."
    exit 1
}

$LaunchArgs = @()
if (-not ($StudioArgs -contains "--server")) {
    $LaunchArgs += @("--server", $ServerUrl)
}
if ($StudioArgs) {
    $LaunchArgs += $StudioArgs
}

Write-Host "[Prism-T] Launching Native GPU Studio: $DesktopExe" -ForegroundColor Magenta
& $DesktopExe @LaunchArgs
exit $LASTEXITCODE
