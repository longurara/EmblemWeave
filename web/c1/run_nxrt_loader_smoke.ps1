#requires -Version 5.1
<#
C1 loader smoke in Chrome (wasm64):
  1. builds libnxrt.a for wasm64 (web/c1/build_nxrt_wasm64.ps1)
  2. embeds raw rtld NSO from the user's dump (web/c1/make_rtld_nso.py)
  3. links web/c1/nxrt_loader_smoke.cpp against libnxrt.a with -DNX_GUEST_PAGED
  4. runs in Chrome: mem::init -> module_load_nso_memory("rtld") -> module_link_all -> relocated slot check
     (rtld DT_RELR restore path and host relocation path) -> unload -> shutdown
Usage: powershell -ExecutionPolicy Bypass -File web\c1\run_nxrt_loader_smoke.ps1
#>
param(
    [string]$Repo = "",
    [string]$Dump = "C:\Users\Hikari\Desktop\fire_embled\Fire Emblem Fortune's weave\updates\131072",
    [string]$Emsdk = "C:\Users\Hikari\emsdk",
    [string]$Chrome = "C:\Program Files\Google\Chrome\Application\chrome.exe",
    [int]$Port = 8800,
    [int]$Jobs = 6
)
$ErrorActionPreference = "Stop"
if (-not $Repo) { $Repo = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path }
Set-Location $Repo
$workRel = "work/web-c1"
$work = Join-Path $Repo $workRel
New-Item -ItemType Directory -Force -Path $work | Out-Null

$venvPy = Join-Path $Repo "work\web-c0\venv\Scripts\python.exe"
if (-not (Test-Path $venvPy)) { throw "missing work\web-c0\venv; run web\c0\run_c0.ps1 first" }
& $venvPy "web/c1/make_rtld_nso.py" (Join-Path $Dump "exefs\rtld") "$workRel\rtld_nso.inc"
if ($LASTEXITCODE -ne 0) { throw "make_rtld_nso.py failed" }

& powershell -NoProfile -ExecutionPolicy Bypass -File "web\c1\build_nxrt_wasm64.ps1" -Repo $Repo -Emsdk $Emsdk -Jobs $Jobs
if ($LASTEXITCODE -ne 0) { throw "libnxrt.a wasm64 build failed" }

$flags = "-std=c++20 -O2 -fexceptions -DNX_GUEST_PAGED -sMEMORY64=1 -sALLOW_MEMORY_GROWTH=1 -sMAXIMUM_MEMORY=4294967296 " +
         "-pthread -sPROXY_TO_PTHREAD=1 -sENVIRONMENT=web -sEXIT_RUNTIME=1 " +
         "-I engine/fefw-recomp/runtime/include -I engine/fefw-recomp/recomp/include -I work/web-c1"
$lib = "$workRel/cmake-runtime64/libnxrt.a"
Write-Host "== linking nxrt loader smoke (wasm64) =="
$cmd = "call `"$Emsdk\emsdk_env.bat`" >nul 2>&1 && em++ $flags web/c1/nxrt_loader_smoke.cpp $lib -o $workRel/nxrt_loader_smoke.html 2>&1"
cmd /c $cmd | ForEach-Object { Write-Host $_ }
if ($LASTEXITCODE -ne 0) { throw "nxrt loader smoke link failed" }

$server = Start-Process -FilePath $venvPy -ArgumentList @("web/c0/serve.py", $workRel, "$Port") `
    -PassThru -WindowStyle Hidden -RedirectStandardOutput "$work\server-loader.out" -RedirectStandardError "$work\server-loader.err"
try {
    for ($i = 0; $i -lt 30; $i++) {
        try { $c = [System.Net.Sockets.TcpClient]::new(); $c.Connect("127.0.0.1", $Port); $c.Dispose(); break } catch { Start-Sleep -Milliseconds 150 }
    }
    Write-Host "== Chrome probe: nxrt loader smoke =="
    $out = & node "web/c0/chrome_probe.mjs" "http://127.0.0.1:$Port/nxrt_loader_smoke.html" $Chrome 45000 "C1 NXRT LOADER DONE" 2>&1
    $out | Set-Content -Path "$workRel/nxrt_loader_smoke.out"
    $out | ForEach-Object { Write-Host $_ }
    if (($out -join "`n") -notmatch "NXRT LOADER SMOKE: PASS") { throw "nxrt loader smoke failed" }
} finally {
    if ($server -and -not $server.HasExited) { Stop-Process -Id $server.Id -Force -ErrorAction SilentlyContinue }
}
Write-Host "C1 NXRT LOADER SMOKE COMPLETE (wasm64, Chrome)"
