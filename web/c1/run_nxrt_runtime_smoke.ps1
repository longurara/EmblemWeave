#requires -Version 5.1
<#
C1 runtime boot smoke in Chrome (wasm64):
  - builds libnxrt.a (web/c1/build_nxrt_wasm64.ps1)
  - embeds raw rtld NSO (web/c1/make_rtld_nso.py)
  - links nxrt_runtime_smoke.cpp with libnxrt.a + libnxrt_zstd.a + libSDL3.a
  - runs nxrt::init (services + HLE hooks), loads/links rtld NSO, prints runtime summary, shuts down
Usage: powershell -ExecutionPolicy Bypass -File web\c1\run_nxrt_runtime_smoke.ps1
#>
param(
    [string]$Repo = "",
    [string]$Dump = "C:\Users\Hikari\Desktop\fire_embled\Fire Emblem Fortune's weave\updates\131072",
    [string]$Emsdk = "C:\Users\Hikari\emsdk",
    [string]$Chrome = "C:\Program Files\Google\Chrome\Application\chrome.exe",
    [int]$Port = 8801,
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

$flags = "-std=c++20 -O1 -fexceptions -DNX_GUEST_PAGED --no-wasm-opt -sMEMORY64=1 -sALLOW_MEMORY_GROWTH=1 -sINITIAL_MEMORY=134217728 -sMAXIMUM_MEMORY=4294967296 " +
         "-pthread -sPROXY_TO_PTHREAD=1 -sENVIRONMENT=web -sEXIT_RUNTIME=1 " +
         "-I engine/fefw-recomp/runtime/include -I engine/fefw-recomp/recomp/include -I work/web-c1 " +
         "-I $workRel/cmake-runtime64/_deps/zstd-src/lib --preload-file work/web-c0/exefs@/exefs"
$libs = "$workRel/cmake-runtime64/libnxrt.a $workRel/cmake-runtime64/libnxrt_zstd.a $workRel/cmake-runtime64/_deps/sdl3-build/libSDL3.a"
$objDir = Join-Path $work "obj-main-paged"
$objs = @(Get-ChildItem -Path $objDir -Filter *.o -ErrorAction SilentlyContinue | ForEach-Object { $_.FullName })
if ($objs.Count -lt 154) { throw "lifted main wasm64-paged objects missing in $objDir ($($objs.Count)); run web/c1/compile_lifted.py work/web-c0/lift/main work/web-c1/obj-main-paged --jobs 8" }
Write-Host "== linking nxrt runtime smoke + lifted main ($($objs.Count) objects, wasm64, NX_GUEST_PAGED) =="
$rsp = Join-Path $work "main_objs.rsp"
($objs | ForEach-Object { $_.Replace('\', '/') }) | Set-Content -Path $rsp -Encoding ascii
$cmd = "call `"$Emsdk\emsdk_env.bat`" >nul 2>&1 && em++ $flags web/c1/nxrt_runtime_smoke.cpp engine/fefw-recomp/runtime/games/fefw/fefw_hle.cpp @`"$rsp`" $libs -o $workRel/nxrt_runtime_smoke.html 2>&1"
cmd /c $cmd | ForEach-Object { Write-Host $_ }
if ($LASTEXITCODE -ne 0) { throw "nxrt runtime smoke link failed" }

$server = Start-Process -FilePath $venvPy -ArgumentList @("web/c0/serve.py", $workRel, "$Port") `
    -PassThru -WindowStyle Hidden -RedirectStandardOutput "$work\server-runtime.out" -RedirectStandardError "$work\server-runtime.err"
try {
    for ($i = 0; $i -lt 30; $i++) {
        try { $c = [System.Net.Sockets.TcpClient]::new(); $c.Connect("127.0.0.1", $Port); $c.Dispose(); break } catch { Start-Sleep -Milliseconds 150 }
    }
    Write-Host "== Chrome probe: nxrt runtime smoke =="
    $out = & node "web/c0/chrome_probe.mjs" "http://127.0.0.1:$Port/nxrt_runtime_smoke.html" $Chrome 300000 "C1 NXRT RUNTIME DONE" 2>&1
    $out | Set-Content -Path "$workRel/nxrt_runtime_smoke.out"
    $out | ForEach-Object { Write-Host $_ }
    if (($out -join "`n") -notmatch "NXRT RUNTIME SMOKE: PASS") { throw "nxrt runtime smoke failed" }
} finally {
    if ($server -and -not $server.HasExited) { Stop-Process -Id $server.Id -Force -ErrorAction SilentlyContinue }
}
Write-Host "C1 NXRT RUNTIME SMOKE COMPLETE (wasm64, Chrome)"
