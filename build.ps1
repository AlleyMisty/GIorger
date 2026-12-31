# Build unlockfps stealth (x64, MinGW-w64 g++/UCRT).
#
#   1) assemble payload.S -> payload.o -> raw .text -> XOR-obfuscated header
#   2) embed administrator manifest + version info
#   3) link the injector (and a manifest-free test build under build/)
#
# The release binary embeds requireAdministrator. The test binary does not,
# so it can be run from a non-elevated test shell against the mock game.
$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$build = Join-Path $root 'build'
$dist = Join-Path $root 'dist'
New-Item -ItemType Directory -Force -Path $build, $dist | Out-Null

$gpp = (Get-Command g++ -ErrorAction Stop).Source
$gcc = (Get-Command gcc -ErrorAction Stop).Source
$windres = (Get-Command windres -ErrorAction Stop).Source
$objcopy = (Get-Command objcopy -ErrorAction Stop).Source
$nm = (Get-Command nm -ErrorAction Stop).Source
$python = (Get-Command python -ErrorAction Stop).Source

Write-Host '[1/4] assembling payload'
& $gpp -c -nostdlib -I (Join-Path $root 'src') `
    (Join-Path $root 'src\payload.S') -o (Join-Path $build 'payload.o')
if ($LASTEXITCODE -ne 0) { throw "payload assemble failed: $LASTEXITCODE" }

& $objcopy -O binary --only-section=.text `
    (Join-Path $build 'payload.o') (Join-Path $build 'payload.bin')
if ($LASTEXITCODE -ne 0) { throw "objcopy failed: $LASTEXITCODE" }

& $python (Join-Path $root 'tools\gen_payload.py') `
    (Join-Path $build 'payload.bin') (Join-Path $build 'payload.o') `
    (Join-Path $build 'payload_blob.h') --nm $nm
if ($LASTEXITCODE -ne 0) { throw "payload header generation failed: $LASTEXITCODE" }

Write-Host '[2/4] compiling resources'
& $windres -i (Join-Path $root 'app.rc') -O coff -o (Join-Path $build 'app.res.o')
if ($LASTEXITCODE -ne 0) { throw "windres failed: $LASTEXITCODE" }
& $windres -i (Join-Path $root 'test.rc') -O coff -o (Join-Path $build 'test.res.o')
if ($LASTEXITCODE -ne 0) { throw "windres test failed: $LASTEXITCODE" }

$common = @(
    '-std=c++17', '-O2', '-s', '-static', '-static-libgcc', '-static-libstdc++',
    '-finput-charset=UTF-8', '-fexec-charset=GBK',
    '-I', (Join-Path $root 'src'), '-I', $build,
    (Join-Path $root 'src\main.cpp'),
    (Join-Path $root 'src\syscalls.cpp'),
    (Join-Path $root 'src\stealth.cpp'),
    (Join-Path $root 'src\ui\unlock_panel.cpp')
)

Write-Host '[3/4] linking release build'
$out = Join-Path $dist 'GIorger.exe'
& $gpp @common (Join-Path $build 'app.res.o') -o $out `
    -mwindows -lpsapi -luser32 -lkernel32 -lcomctl32 -lgdi32
if ($LASTEXITCODE -ne 0) { throw "g++ release link failed: $LASTEXITCODE" }

Write-Host '[4/4] linking manifest-free test build'
$testOut = Join-Path $build 'GIorgerTest.exe'
& $gpp @common (Join-Path $build 'test.res.o') -o $testOut -lpsapi -luser32 -lkernel32 -lcomctl32 -lgdi32
if ($LASTEXITCODE -ne 0) { throw "g++ test link failed: $LASTEXITCODE" }

Get-Item $out, $testOut | Select-Object FullName, Length | Format-Table -AutoSize

Write-Host '[agent] compiling MinHook'
$mhRoot = Join-Path $root 'src\minhook'
$mhObjs = @()
foreach ($f in @(Get-ChildItem (Join-Path $mhRoot 'src\*.c')) + @(Get-ChildItem (Join-Path $mhRoot 'src\hde\*.c'))) {
    $obj = Join-Path $build ('mh_' + $f.BaseName + '.o')
    & $gcc -c -O2 -fPIC -I (Join-Path $mhRoot 'include') -I (Join-Path $mhRoot 'src') -I (Join-Path $mhRoot 'src\hde') $f.FullName -o $obj
    if ($LASTEXITCODE -ne 0) { throw "MinHook compile failed: $($f.Name)" }
    $mhObjs += $obj
}

Write-Host '[agent] linking unlockfps_agent.dll'
$agentOut = Join-Path $dist 'GIorgerCore.dll'
& $gpp -std=c++17 -O2 -shared -static-libgcc -static-libstdc++ `
    -I (Join-Path $root 'src') -I (Join-Path $mhRoot 'include') `
    (Join-Path $root 'src\agent\agent_main.cpp') @mhObjs `
    -o $agentOut -lpsapi -luser32 -lkernel32
if ($LASTEXITCODE -ne 0) { throw "agent DLL link failed: $LASTEXITCODE" }
Copy-Item -LiteralPath $agentOut -Destination (Join-Path $build 'GIorgerCore.dll') -Force
Get-Item $agentOut | Select-Object FullName, Length | Format-Table -AutoSize

Write-Host '[panel] linking GIorgerPanel.dll (embeddable UI)'
$panelOut = Join-Path $dist 'GIorgerPanel.dll'
& $gpp -std=c++17 -O2 -shared -static-libgcc -static-libstdc++ `
    -finput-charset=UTF-8 -fexec-charset=GBK -I (Join-Path $root 'src') `
    (Join-Path $root 'src\ui\unlock_panel.cpp') `
    (Join-Path $root 'src\panel\panel_dll.cpp') `
    -o $panelOut -luser32 -lgdi32 -lkernel32
if ($LASTEXITCODE -ne 0) { throw "panel DLL link failed: $LASTEXITCODE" }
Copy-Item -LiteralPath $panelOut -Destination (Join-Path $build 'GIorgerPanel.dll') -Force
Get-Item $panelOut | Select-Object FullName, Length | Format-Table -AutoSize
