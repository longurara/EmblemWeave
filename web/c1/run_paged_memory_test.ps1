#requires -Version 5.1
<#
C1 paged guest-memory test (wasm64): exercises platform_web's 64 KiB page table:
  reserve_fixed + commit + lifted rtld code (NX_GUEST_PAGED), and Section shared chunks across a
  primary view and an alias view with decommit/recommit through the alias.
Usage: powershell -ExecutionPolicy Bypass -File web\c1\run_paged_memory_test.ps1
#>
param(
    [string]$Repo = "",
    [string]$Dump = "C:\Users\Hikari\Desktop\fire_embled\Fire Emblem Fortune's weave\updates\131072",
    [string]$Emsdk = "C:\Users\Hikari\emsdk",
    [string]$Chrome = "C:\Program Files\Google\Chrome\Application\chrome.exe",
    [int]$Port = 8797
)
$ErrorActionPreference = "Stop"
if (-not $Repo) { $Repo = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path }
Set-Location $Repo
$workRel = "work/web-c1"
$work = Join-Path $Repo $workRel
New-Item -ItemType Directory -Force -Path $work | Out-Null

$venvPy = Join-Path $Repo "work\web-c0\venv\Scripts\python.exe"
if (-not (Test-Path $venvPy)) { throw "missing work\web-c0\venv; run web\c0\run_c0.ps1 first" }
if (-not (Test-Path "$workRel\rtld_image.inc")) {
    & $venvPy "web/c1/make_rtld_image.py" (Join-Path $Dump "exefs\rtld") "$workRel\rtld_image.inc"
    if ($LASTEXITCODE -ne 0) { throw "make_rtld_image.py failed" }
}
$lift = "work/web-c0/lift/rtld-orig"
if (-not (Test-Path "$lift\module_rtld.cpp")) { $lift = "work/web-c0/lift/rtld" }
if (-not (Test-Path "$lift\module_rtld.cpp")) { throw "lifted rtld not found; run web\c0\run_c0.ps1 first" }

$flags = "-std=c++20 -O2 -fno-exceptions -fno-rtti -fno-strict-aliasing -ffp-contract=off -DNX_GUEST_PAGED " +
         "-sMEMORY64=1 -sALLOW_MEMORY_GROWTH=1 -sMAXIMUM_MEMORY=4294967296 -pthread -sPROXY_TO_PTHREAD=1 -sENVIRONMENT=web -sEXIT_RUNTIME=1 " +
         "-I engine/fefw-recomp/runtime/include -I engine/fefw-recomp/recomp/include -I work/web-c1"
$sources = "web/c1/paged_memory_test.cpp engine/fefw-recomp/runtime/src/platform/web/platform_web.cpp engine/fefw-recomp/runtime/src/platform/web/write_watch_web.cpp $lift/c_000.cpp $lift/c_001.cpp $lift/module_rtld.cpp"
Write-Host "== building paged memory test wasm64 =="
$cmd = "call `"$Emsdk\emsdk_env.bat`" >nul 2>&1 && em++ $flags $sources -o $workRel/paged_memory_test.html 2>&1"
cmd /c $cmd | ForEach-Object { Write-Host $_ }
if ($LASTEXITCODE -ne 0) { throw "em++ failed" }

$server = Start-Process -FilePath $venvPy -ArgumentList @("web/c0/serve.py", $workRel, "$Port") `
    -PassThru -WindowStyle Hidden -RedirectStandardOutput "$work\server-paged.out" -RedirectStandardError "$work\server-paged.err"
try {
    for ($i = 0; $i -lt 30; $i++) {
        try { $c = [System.Net.Sockets.TcpClient]::new(); $c.Connect("127.0.0.1", $Port); $c.Dispose(); break } catch { Start-Sleep -Milliseconds 150 }
    }
    $out = & node "web/c0/chrome_probe.mjs" "http://127.0.0.1:$Port/paged_memory_test.html" $Chrome 30000 "C1 PAGED MEMORY DONE" 2>&1
    $out | Set-Content -Path "$workRel/paged_memory.out"
    $out | ForEach-Object { Write-Host $_ }
    if (($out -join "`n") -notmatch "PAGED MEMORY TEST: PASS") { throw "paged memory test failed" }
} finally {
    if ($server -and -not $server.HasExited) { Stop-Process -Id $server.Id -Force -ErrorAction SilentlyContinue }
}
Write-Host "C1 PAGED MEMORY TEST COMPLETE (wasm64, Chrome)"
