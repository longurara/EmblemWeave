#requires -Version 5.1
<#
C1 executable nxrt boot smoke in Chrome:
  1. builds libnxrt.a for wasm64 (web/c1/build_nxrt_wasm64.ps1)
  2. links web/c1/nxrt_boot_smoke.cpp against it with -DNX_GUEST_PAGED
  3. runs in headless Chrome: mem::init, heap_create, heap_commit, guest heap writes, is_mapped,
     heap_decommit/heap_commit and shutdown
Usage: powershell -ExecutionPolicy Bypass -File web\c1\run_nxrt_boot_smoke.ps1
#>
param(
    [string]$Repo = "",
    [string]$Emsdk = "C:\Users\Hikari\emsdk",
    [string]$Chrome = "C:\Program Files\Google\Chrome\Application\chrome.exe",
    [int]$Port = 8796,
    [int]$Jobs = 6
)
$ErrorActionPreference = "Stop"
if (-not $Repo) { $Repo = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path }
Set-Location $Repo
$workRel = "work/web-c1"
$work = Join-Path $Repo $workRel
New-Item -ItemType Directory -Force -Path $work | Out-Null
& powershell -NoProfile -ExecutionPolicy Bypass -File "web\c1\build_nxrt_wasm64.ps1" -Repo $Repo -Emsdk $Emsdk -Jobs $Jobs
if ($LASTEXITCODE -ne 0) { throw "libnxrt.a wasm64 build failed" }

$flags = "-std=c++20 -O2 -fexceptions -DNX_GUEST_PAGED -sMEMORY64=1 -sALLOW_MEMORY_GROWTH=1 -sMAXIMUM_MEMORY=4294967296 " +
         "-pthread -sPROXY_TO_PTHREAD=1 -sENVIRONMENT=web -sEXIT_RUNTIME=1 " +
         "-I engine/fefw-recomp/runtime/include -I engine/fefw-recomp/recomp/include"
$lib = "$workRel/cmake-runtime64/libnxrt.a"
Write-Host "== linking nxrt boot smoke (wasm64) =="
$cmd = "call `"$Emsdk\emsdk_env.bat`" >nul 2>&1 && em++ $flags web/c1/nxrt_boot_smoke.cpp $lib -o $workRel/nxrt_boot_smoke.html 2>&1"
cmd /c $cmd | ForEach-Object { Write-Host $_ }
if ($LASTEXITCODE -ne 0) { throw "nxrt boot smoke link failed" }

$venvPy = Join-Path $Repo "work\web-c0\venv\Scripts\python.exe"
if (-not (Test-Path $venvPy)) { $venvPy = "python" }
$server = Start-Process -FilePath $venvPy -ArgumentList @("web/c0/serve.py", $workRel, "$Port") `
    -PassThru -WindowStyle Hidden -RedirectStandardOutput "$work\server-boot.out" -RedirectStandardError "$work\server-boot.err"
try {
    for ($i = 0; $i -lt 30; $i++) {
        try { $c = [System.Net.Sockets.TcpClient]::new(); $c.Connect("127.0.0.1", $Port); $c.Dispose(); break } catch { Start-Sleep -Milliseconds 150 }
    }
    Write-Host "== Chrome probe: nxrt boot smoke =="
    $out = & node "web/c0/chrome_probe.mjs" "http://127.0.0.1:$Port/nxrt_boot_smoke.html" $Chrome 45000 "C1 NXRT BOOT DONE" 2>&1
    $out | Set-Content -Path "$workRel/nxrt_boot_smoke.out"
    $out | ForEach-Object { Write-Host $_ }
    if (($out -join "`n") -notmatch "NXRT BOOT SMOKE: PASS") { throw "nxrt boot smoke failed" }
} finally {
    if ($server -and -not $server.HasExited) { Stop-Process -Id $server.Id -Force -ErrorAction SilentlyContinue }
}
Write-Host "C1 NXRT BOOT SMOKE COMPLETE (wasm64, Chrome)"
