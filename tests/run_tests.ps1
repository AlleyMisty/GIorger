# End-to-end tests for the stealth FPS unlocker against tests/mock_game.exe.
#
# Covers:
#   - default thread-hijack injection (module code cave in bcrypt.dll)
#   - exact initial --fps override
#   - live SET 1-fps granularity and 60..1000 bounds via the control pipe
#   - direct NtCreateThreadEx mode
#   - private RX fallback mode
#
# The release binary requires Administrator; these tests use the
# manifest-free build\unlockfps_stealth_test.exe so they can run unelevated.
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$run = Join-Path $root 'build\test_run'
$testExe = Join-Path $root 'build\GIorgerTest.exe'
$mockExe = Join-Path $root 'tests\mock_game.exe'
New-Item -ItemType Directory -Force -Path $run | Out-Null
$env:UNLOCKFPS_PIPE_NAME = "unlockfps_stealth_test_$PID"

$script:passed = 0
$script:failed = 0

function Assert-True {
    param([bool]$Condition, [string]$Message)
    if ($Condition) {
        $script:passed++
        Write-Host "  PASS  $Message"
    } else {
        $script:failed++
        Write-Host "  FAIL  $Message" -ForegroundColor Red
    }
}

function Stop-TestProcesses {
    Get-Process mock_game, unlockfps_stealth_test -ErrorAction SilentlyContinue |
        Stop-Process -Force -ErrorAction SilentlyContinue
    Start-Sleep -Milliseconds 150
}

function Write-TestConfig {
    param([int]$Fps = 120)
    $cfg = Join-Path $run 'fps_config.ini'
    Remove-Item -LiteralPath $cfg -Force -ErrorAction SilentlyContinue
    $text = "[Setting]`r`nPath=$mockExe`r`nFPS=$Fps`r`nhide=1`r`n" +
            "FovEnabled=0`r`nFov=90`r`nFovRecover=0`r`nBurstCameraDisable=0`r`n" +
            "FpsClampMode=1`r`nBackgroundFpsLimit=0`r`nChallengeGuard=0`r`n"
    [System.IO.File]::WriteAllText($cfg, $text, [System.Text.Encoding]::ASCII)
}

function Start-Injector {
    param([string[]]$ExtraArgs = @(), [string]$Tag = 'run')
    $log = Join-Path $run 'mock_fps.log'
    $flog = Join-Path $run 'mock_features.log'
    Remove-Item -LiteralPath $log, $flog -ErrorAction SilentlyContinue
    $env:MOCK_FPS_LOG = $log
    $env:MOCK_FEATURE_LOG = $flog
    $out = Join-Path $run "$Tag.out"
    $err = Join-Path $run "$Tag.err"
    Remove-Item -LiteralPath $out, $err -ErrorAction SilentlyContinue
    $allArgs = @('--nogui') + $ExtraArgs
    return Start-Process -FilePath $testExe -ArgumentList $allArgs -WorkingDirectory $run `
        -RedirectStandardOutput $out -RedirectStandardError $err -PassThru -WindowStyle Hidden
}

function Invoke-Pipe {
    param([string[]]$Arguments)
    $lines = & $testExe @Arguments 2>$null
    return ($lines -join "`n").Trim()
}

function Wait-Ready {
    param([int]$TimeoutMs = 6000)
    $deadline = [DateTime]::UtcNow.AddMilliseconds($TimeoutMs)
    while ([DateTime]::UtcNow -lt $deadline) {
        $r = Invoke-Pipe @('--get')
        if ($r -match 'heartbeat=(\d+) state=1') { return $r }
        Start-Sleep -Milliseconds 100
    }
    return ''
}

function Get-LastMockFps {
    $log = Join-Path $run 'mock_fps.log'
    if (-not (Test-Path -LiteralPath $log)) { return -1 }
    $last = Get-Content -LiteralPath $log -Tail 1 -ErrorAction SilentlyContinue
    if (-not $last) { return -1 }
    $parts = $last.Trim() -split '\s+'
    if ($parts.Count -lt 2) { return -1 }
    return [int]$parts[-1]
}

function Wait-MockFps {
    param([int]$Expected, [int]$TimeoutMs = 2000)
    $deadline = [DateTime]::UtcNow.AddMilliseconds($TimeoutMs)
    while ([DateTime]::UtcNow -lt $deadline) {
        if ((Get-LastMockFps) -eq $Expected) { return $true }
        Start-Sleep -Milliseconds 25
    }
    return $false
}

function Get-LastFeatures {
    $flog = Join-Path $run 'mock_features.log'
    if (-not (Test-Path -LiteralPath $flog)) { return $null }
    $last = Get-Content -LiteralPath $flog -Tail 1 -ErrorAction SilentlyContinue
    if (-not $last) { return $null }
    $p = $last.Trim() -split '\s+'
    if ($p.Count -lt 4) { return $null }
    return @{ Getter = [int]$p[1]; Fov = [double]::Parse($p[2], [Globalization.CultureInfo]::InvariantCulture); Event = [int]$p[3] }
}

function Wait-Features {
    param([int]$Getter, [double]$Fov, [int]$Event, [int]$TimeoutMs = 3000)
    $deadline = [DateTime]::UtcNow.AddMilliseconds($TimeoutMs)
    while ([DateTime]::UtcNow -lt $deadline) {
        $f = Get-LastFeatures
        if ($f -and $f.Getter -eq $Getter -and [Math]::Abs($f.Fov - $Fov) -lt 0.01 -and $f.Event -eq $Event) {
            return $true
        }
        Start-Sleep -Milliseconds 25
    }
    return $false
}

function Test-Injection {
    param([string]$Name, [string[]]$ExtraArgs, [int]$InitialFps, [int]$SetFps = 0,
          [string]$ExpectedMethod = '', [switch]$Boundaries,
          [int]$ExpectGetter = -999, [double]$ExpectFov = -1, [int]$ExpectEvent = -1)
    Write-Host "`n== $Name =="
    Stop-TestProcesses
    Write-TestConfig -Fps 120
    $p = Start-Injector -ExtraArgs $ExtraArgs -Tag ($Name -replace '[^A-Za-z0-9]', '_')
    $ready = Wait-Ready
    if (-not $ready) {
        Assert-True $false "injector became ready (output below)"
        $tag = $Name -replace '[^A-Za-z0-9]', '_'
        Get-Content (Join-Path $run "$tag.out") -ErrorAction SilentlyContinue | ForEach-Object { Write-Host "    $_" }
        Get-Content (Join-Path $run "$tag.err") -ErrorAction SilentlyContinue | ForEach-Object { Write-Host "    $_" }
        Stop-TestProcesses
        return
    }
    Assert-True ($ready -match "applied=$InitialFps") "initial applied FPS = $InitialFps ($ready)"
    Assert-True (Wait-MockFps -Expected $InitialFps) "mock game reports $InitialFps"
    if ($ExpectedMethod) {
        $tag = $Name -replace '[^A-Za-z0-9]', '_'
        $text = [string](Get-Content (Join-Path $run "$tag.out") -Raw -ErrorAction SilentlyContinue)
        Assert-True ([bool]($text -match [regex]::Escape($ExpectedMethod))) "injection method = $ExpectedMethod"
    }
    if ($ExpectGetter -ne -999) {
        $ok = Wait-Features -Getter $ExpectGetter -Fov $ExpectFov -Event $ExpectEvent
        $f = Get-LastFeatures
        $desc = if ($f) { "getter=$($f.Getter) fov=$($f.Fov) event=$($f.Event)" } else { "no feature log" }
        Assert-True $ok "mock features getter=$ExpectGetter fov=$ExpectFov event=$ExpectEvent ($desc)"
    }

    if ($SetFps -gt 0) {
        $resp = Invoke-Pipe @('--set', "$SetFps")
        Assert-True ($resp -eq "OK $SetFps") "pipe SET $SetFps accepted ($resp)"
        Assert-True (Wait-MockFps -Expected $SetFps -TimeoutMs 1500) "mock game reflects $SetFps in real time"
        $ready2 = Invoke-Pipe @('--get')
        Assert-True ($ready2 -match "applied=$SetFps") "GET reports applied=$SetFps ($ready2)"
    }

    if ($Boundaries) {
        $resp = Invoke-Pipe @('--set', '61')
        Assert-True ($resp -eq 'OK 61') "unit step target 61 accepted"
        Assert-True (Wait-MockFps -Expected 61 -TimeoutMs 1500) "mock game reflects exact 61 FPS"
        $resp = Invoke-Pipe @('--set', '1000')
        Assert-True ($resp -eq 'OK 1000') "upper boundary 1000 accepted"
        Assert-True (Wait-MockFps -Expected 1000 -TimeoutMs 1500) "mock game reflects 1000 FPS"
        $resp = Invoke-Pipe @('--set', '59')
        Assert-True (($LASTEXITCODE -ne 0) -or ($resp -match '^ERR')) "below-range 59 rejected"
        $resp = Invoke-Pipe @('--set', '1001')
        Assert-True (($LASTEXITCODE -ne 0) -or ($resp -match '^ERR')) "above-range 1001 rejected"
        $after = Invoke-Pipe @('--get')
        Assert-True ($after -match 'applied=1000') "invalid values left FPS unchanged ($after)"
    }

    $p.Refresh()
    Assert-True (-not $p.HasExited) "injector still running"
    Stop-TestProcesses
}

if (-not (Test-Path -LiteralPath $mockExe)) {
    Write-Host 'mock_game.exe missing; compiling...'
    & g++ -std=c++17 -O2 -s -static -static-libgcc -static-libstdc++ `
        (Join-Path $root 'tests\mock_game.cpp') -o $mockExe -luser32 -lkernel32
    if ($LASTEXITCODE -ne 0) { throw 'mock_game build failed' }
}
if (-not (Test-Path -LiteralPath $testExe)) {
    Write-Host 'test build missing; running build.ps1...'
    & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $root 'build.ps1')
    if ($LASTEXITCODE -ne 0) { throw 'unlocker build failed' }
}

Stop-TestProcesses

Test-Injection -Name 'agent-full' -ExtraArgs @('--fps', '124', '--inject=agent', '--fov', '95', '--burst-camera', 'on', '--fps-clamp', '1') -InitialFps 124 -SetFps 137 -ExpectedMethod '完整功能模式' -ExpectGetter 120 -ExpectFov 95 -ExpectEvent 1 -Boundaries
Test-Injection -Name 'agent-clamp2' -ExtraArgs @('--fps', '126', '--inject=agent', '--fov', '100', '--burst-camera', 'on', '--fps-clamp', '2') -InitialFps 126 -ExpectedMethod '完整功能模式' -ExpectGetter 60 -ExpectFov 100 -ExpectEvent 1
Test-Injection -Name 'agent-off' -ExtraArgs @('--fps', '121', '--inject=agent', '--no-fov', '--burst-camera', 'off', '--fps-clamp', '0') -InitialFps 121 -ExpectedMethod '完整功能模式' -ExpectGetter 999 -ExpectFov 45 -ExpectEvent 0
Test-Injection -Name 'agent-guard' -ExtraArgs @('--fps', '300', '--inject=agent', '--challenge-guard', 'on', '--fps-clamp', '1', '--burst-camera', 'off') -InitialFps 120 -ExpectedMethod '完整功能模式' -ExpectGetter 60 -ExpectFov 45 -ExpectEvent 0
Test-Injection -Name 'early-apc' -ExtraArgs @('--fps', '123', '--inject=early') -InitialFps 123 -SetFps 137 -ExpectedMethod '兼容模式' -Boundaries
Test-Injection -Name 'hijack' -ExtraArgs @('--fps', '120', '--inject=hijack') -InitialFps 120 -SetFps 137 -ExpectedMethod '兼容模式' -Boundaries
Test-Injection -Name 'hijack-module' -ExtraArgs @('--fps', '121', '--inject=hijack', '--module=bcrypt.dll') -InitialFps 121 -ExpectedMethod '兼容模式'
Test-Injection -Name 'direct-thread' -ExtraArgs @('--fps', '137', '--inject=thread') -InitialFps 137 -SetFps 211 -ExpectedMethod '兼容模式'
Test-Injection -Name 'private-rx' -ExtraArgs @('--fps', '122', '--inject=thread', '--private') -InitialFps 122 -ExpectedMethod '兼容模式'

Stop-TestProcesses
Write-Host "`n===== RESULT: $script:passed passed, $script:failed failed ====="
if ($script:failed -gt 0) { exit 1 }
exit 0
