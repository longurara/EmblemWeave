#requires -Version 5.1
<#
C0 reproducible spike:
  1. creates a local Python venv with the lifter requirements
  2. lifts rtld from the user's own dump at a low guest base (0x04000000)
  3. builds the lifted C++ as wasm32 and wasm64 (Node + Chrome, pthreads for Chrome)
  4. runs the Node tests and headless Chrome probes (COOP/COEP server)
  5. runs the WebGPU adapter probe

Usage (from repository root):
  powershell -ExecutionPolicy Bypass -File web\c0\run_c0.ps1
#>
param(
    [string]$Repo = "",
    [string]$Dump = "C:\Users\Hikari\Desktop\fire_embled\Fire Emblem Fortune's weave\updates\131072",
    [string]$Emsdk = "C:\Users\Hikari\emsdk",
    [string]$Chrome = "C:\Program Files\Google\Chrome\Application\chrome.exe",
    [int]$BasePort = 8785
)

$ErrorActionPreference = "Stop"
if (-not $Repo) { $Repo = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path }
Set-Location $Repo

$workRel = "work/web-c0"
$work = Join-Path $Repo $workRel
New-Item -ItemType Directory -Force -Path $work | Out-Null
$recomp = Join-Path $Repo "engine\fefw-recomp\recomp"
$venv = Join-Path $work "venv"
$venvPy = Join-Path $venv "Scripts\python.exe"

# --- Python venv -----------------------------------------------------------
$pyRoot = Get-ChildItem (Join-Path $Emsdk "python") -Directory | Sort-Object Name -Descending | Select-Object -First 1
$emsdkPy = Join-Path $pyRoot.FullName "python.exe"
if (-not (Test-Path $emsdkPy)) { throw "Emscripten Python not found under $Emsdk\python" }
if (-not (Test-Path $venvPy)) {
    Write-Host "== creating venv =="
    & $emsdkPy -m venv $venv
}
& $venvPy -c "import capstone, lz4, zbic, zstandard" 2>$null
if ($LASTEXITCODE -ne 0) {
    Write-Host "== installing lifter requirements =="
    & $venvPy -m pip install --disable-pip-version-check -r (Join-Path $recomp "requirements-player.txt")
    if ($LASTEXITCODE -ne 0) { throw "pip install failed" }
}

# --- lift rtld at a low guest base ----------------------------------------
$rtld = Join-Path $Dump "exefs\rtld"
if (-not (Test-Path $rtld)) { throw "rtld not found at $rtld (pass -Dump <update folder>)" }
Write-Host "== lifting rtld at 0x04000000 =="
Push-Location $recomp
& $venvPy -m nxrecomp lift $rtld (Join-Path $work "lift\rtld-low") --game fefw --name rtld --base 0x4000000 --index 5 --jobs 4 --shards 2
$liftExit = $LASTEXITCODE
Pop-Location
if ($liftExit -ne 0) { throw "nxrecomp lift failed" }

Write-Host "== lifting rtld at 0x7700000000 (translated-memory variant) =="
Push-Location $recomp
& $venvPy -m nxrecomp lift $rtld (Join-Path $work "lift\rtld-orig") --game fefw --name rtld --base 0x7700000000 --index 5 --jobs 4 --shards 2
$liftExit = $LASTEXITCODE
Pop-Location
if ($liftExit -ne 0) { throw "nxrecomp lift failed" }

# --- Emscripten builds -----------------------------------------------------
$include = "-std=c++20 -O2 -fno-exceptions -fno-rtti -fno-strict-aliasing -ffp-contract=off -I engine/fefw-recomp/recomp/include"
$common = "$include web/c0/harness.cpp $workRel/lift/rtld-low/c_000.cpp $workRel/lift/rtld-low/c_001.cpp $workRel/lift/rtld-low/module_rtld.cpp"
$commonT = "$include -DNX_GUEST_TRANSLATED web/c0/harness.cpp $workRel/lift/rtld-orig/c_000.cpp $workRel/lift/rtld-orig/c_001.cpp $workRel/lift/rtld-orig/module_rtld.cpp"
$browserFlags = "-pthread -sPROXY_TO_PTHREAD=1 -sENVIRONMENT=web -sEXIT_RUNTIME=1"
New-Item -ItemType Directory -Force -Path "$work\out32", "$work\out64", "$work\web32", "$work\web64", "$work\out32t", "$work\out64t", "$work\web32t", "$work\web64t" | Out-Null

function Invoke-Emxx([string]$sources, [string]$extra, [string]$out) {
    $cmd = "call `"$Emsdk\emsdk_env.bat`" >nul 2>&1 && em++ $sources $extra -o $out 2>&1"
    cmd /c $cmd | ForEach-Object { Write-Host $_ }
    if ($LASTEXITCODE -ne 0) { throw "em++ failed: $out" }
}

Write-Host "== building Node wasm32 / wasm64 (identity low-base) =="
Invoke-Emxx $common "-sENVIRONMENT=node" "$workRel/out32/rtld_test.js"
Invoke-Emxx $common "-sENVIRONMENT=node -sMEMORY64=1" "$workRel/out64/rtld_test.js"
Write-Host "== building Chrome wasm32 / wasm64 (identity low-base, pthreads) =="
Invoke-Emxx $common $browserFlags "$workRel/web32/rtld_test.html"
Invoke-Emxx $common "$browserFlags -sMEMORY64=1" "$workRel/web64/rtld_test.html"
Write-Host "== building Node/Chrome wasm32 / wasm64 (translated guest arena) =="
Invoke-Emxx $commonT "-sENVIRONMENT=node" "$workRel/out32t/rtld_test.js"
Invoke-Emxx $commonT "-sENVIRONMENT=node -sMEMORY64=1" "$workRel/out64t/rtld_test.js"
Invoke-Emxx $commonT $browserFlags "$workRel/web32t/rtld_test.html"
Invoke-Emxx $commonT "$browserFlags -sMEMORY64=1" "$workRel/web64t/rtld_test.html"

foreach ($v in @(
    @{ Name = "node wasm32 identity"; Path = "$workRel/out32/rtld_test.js" },
    @{ Name = "node wasm64 identity"; Path = "$workRel/out64/rtld_test.js" },
    @{ Name = "node wasm32 translated"; Path = "$workRel/out32t/rtld_test.js" },
    @{ Name = "node wasm64 translated"; Path = "$workRel/out64t/rtld_test.js" }
)) {
    Write-Host "== $($v.Name) =="
    $out = & node (Join-Path $Repo $v.Path) 2>&1
    $out | ForEach-Object { Write-Host $_ }
    if (($out -join "`n") -notmatch "C0 SPIKE: PASS") { throw "$($v.Name) did not pass" }
}

function Start-StaticServer([string]$directory, [int]$port, [string]$tag) {
    $stdout = Join-Path $work "server-$tag.out"
    $stderr = Join-Path $work "server-$tag.err"
    $proc = Start-Process -FilePath $venvPy -ArgumentList @("web/c0/serve.py", $directory, "$port") `
        -PassThru -WindowStyle Hidden -RedirectStandardOutput $stdout -RedirectStandardError $stderr
    for ($i = 0; $i -lt 30; $i++) {
        try {
            $client = [System.Net.Sockets.TcpClient]::new()
            $client.Connect("127.0.0.1", $port)
            $client.Dispose()
            return $proc
        } catch {
            Start-Sleep -Milliseconds 150
        }
    }
    throw "static server did not start on port $port ($tag)"
}

$servers = @()
try {
    Write-Host "== Chrome probe: wasm32 + pthreads (identity low-base) =="
    $servers += Start-StaticServer "$workRel\web32" ($BasePort + 0) "web32"
    $out = & node "web/c0/chrome_probe.mjs" "http://127.0.0.1:$($BasePort + 0)/rtld_test.html" $Chrome 45000 "C0 SPIKE:" 2>&1
    $out | ForEach-Object { Write-Host $_ }
    if (($out -join "`n") -notmatch "C0 SPIKE: PASS") { throw "Chrome wasm32 identity probe failed" }

    Write-Host "== Chrome probe: wasm64 + pthreads (identity low-base) =="
    $servers += Start-StaticServer "$workRel\web64" ($BasePort + 1) "web64"
    $out = & node "web/c0/chrome_probe.mjs" "http://127.0.0.1:$($BasePort + 1)/rtld_test.html" $Chrome 45000 "C0 SPIKE:" 2>&1
    $out | ForEach-Object { Write-Host $_ }
    if (($out -join "`n") -notmatch "C0 SPIKE: PASS") { throw "Chrome wasm64 identity probe failed" }

    Write-Host "== Chrome probe: wasm32 + pthreads (translated guest arena) =="
    $servers += Start-StaticServer "$workRel\web32t" ($BasePort + 2) "web32t"
    $out = & node "web/c0/chrome_probe.mjs" "http://127.0.0.1:$($BasePort + 2)/rtld_test.html" $Chrome 45000 "C0 SPIKE:" 2>&1
    $out | ForEach-Object { Write-Host $_ }
    if (($out -join "`n") -notmatch "C0 SPIKE: PASS") { throw "Chrome wasm32 translated probe failed" }

    Write-Host "== Chrome probe: wasm64 + pthreads (translated guest arena) =="
    $servers += Start-StaticServer "$workRel\web64t" ($BasePort + 3) "web64t"
    $out = & node "web/c0/chrome_probe.mjs" "http://127.0.0.1:$($BasePort + 3)/rtld_test.html" $Chrome 45000 "C0 SPIKE:" 2>&1
    $out | ForEach-Object { Write-Host $_ }
    if (($out -join "`n") -notmatch "C0 SPIKE: PASS") { throw "Chrome wasm64 translated probe failed" }

    Write-Host "== Chrome probe: WebGPU adapter (informational) =="
    $servers += Start-StaticServer "web\c0" ($BasePort + 4) "gpu"
    $out = & node "web/c0/chrome_probe.mjs" "http://127.0.0.1:$($BasePort + 4)/gpu_probe.html" $Chrome 20000 "GPU PROBE DONE" 2>&1
    $out | ForEach-Object { Write-Host $_ }

    Write-Host "== Chrome probe: WebGPU render-pass smoke =="
    $servers += Start-StaticServer "web\c0" ($BasePort + 5) "webgpu-smoke"
    $out = & node "web/c0/chrome_probe.mjs" "http://127.0.0.1:$($BasePort + 5)/webgpu_smoke.html" $Chrome 25000 "WEBGPU SMOKE:" 2>&1
    $out | ForEach-Object { Write-Host $_ }
    if (($out -join "`n") -notmatch "WEBGPU SMOKE: PASS") { throw "WebGPU smoke probe failed" }
} finally {
    foreach ($s in $servers) {
        if ($s -and -not $s.HasExited) { Stop-Process -Id $s.Id -Force -ErrorAction SilentlyContinue }
    }
}
Write-Host "C0 COMPLETE"
