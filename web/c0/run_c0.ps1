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

# --- Emscripten builds -----------------------------------------------------
$common = "-std=c++20 -O2 -fno-exceptions -fno-rtti -fno-strict-aliasing -ffp-contract=off " +
          "-I engine/fefw-recomp/recomp/include " +
          "web/c0/harness.cpp $workRel/lift/rtld-low/c_000.cpp $workRel/lift/rtld-low/c_001.cpp $workRel/lift/rtld-low/module_rtld.cpp"
$browserFlags = "-pthread -sPROXY_TO_PTHREAD=1 -sENVIRONMENT=web -sEXIT_RUNTIME=1"
New-Item -ItemType Directory -Force -Path "$work\out32", "$work\out64", "$work\web32", "$work\web64" | Out-Null

function Invoke-Emxx([string]$extra, [string]$out) {
    $cmd = "call `"$Emsdk\emsdk_env.bat`" >nul 2>&1 && em++ $common $extra -o $out 2>&1"
    cmd /c $cmd | ForEach-Object { Write-Host $_ }
    if ($LASTEXITCODE -ne 0) { throw "em++ failed: $out" }
}

Write-Host "== building Node wasm32 / wasm64 =="
Invoke-Emxx "-sENVIRONMENT=node" "$workRel/out32/rtld_test.js"
Invoke-Emxx "-sENVIRONMENT=node -sMEMORY64=1" "$workRel/out64/rtld_test.js"
Write-Host "== building Chrome wasm32 / wasm64 (pthreads) =="
Invoke-Emxx $browserFlags "$workRel/web32/rtld_test.html"
Invoke-Emxx "$browserFlags -sMEMORY64=1" "$workRel/web64/rtld_test.html"

foreach ($v in @(@{Name = "node wasm32"; Path = "$workRel/out32/rtld_test.js" }, @{Name = "node wasm64"; Path = "$workRel/out64/rtld_test.js" })) {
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
    Write-Host "== Chrome probe: wasm32 + pthreads =="
    $servers += Start-StaticServer "$workRel\web32" ($BasePort + 0) "web32"
    $out = & node "web/c0/chrome_probe.mjs" "http://127.0.0.1:$($BasePort + 0)/rtld_test.html" $Chrome 45000 "C0 SPIKE:" 2>&1
    $out | ForEach-Object { Write-Host $_ }
    if (($out -join "`n") -notmatch "C0 SPIKE: PASS") { throw "Chrome wasm32 probe failed" }

    Write-Host "== Chrome probe: wasm64 + pthreads =="
    $servers += Start-StaticServer "$workRel\web64" ($BasePort + 1) "web64"
    $out = & node "web/c0/chrome_probe.mjs" "http://127.0.0.1:$($BasePort + 1)/rtld_test.html" $Chrome 45000 "C0 SPIKE:" 2>&1
    $out | ForEach-Object { Write-Host $_ }
    if (($out -join "`n") -notmatch "C0 SPIKE: PASS") { throw "Chrome wasm64 probe failed" }

    Write-Host "== Chrome probe: WebGPU adapter (informational) =="
    $servers += Start-StaticServer "web\c0" ($BasePort + 2) "gpu"
    $out = & node "web/c0/chrome_probe.mjs" "http://127.0.0.1:$($BasePort + 2)/gpu_probe.html" $Chrome 20000 "GPU PROBE DONE" 2>&1
    $out | ForEach-Object { Write-Host $_ }
} finally {
    foreach ($s in $servers) {
        if ($s -and -not $s.HasExited) { Stop-Process -Id $s.Id -Force -ErrorAction SilentlyContinue }
    }
}
Write-Host "C0 COMPLETE"
