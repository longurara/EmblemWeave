#requires -Version 5.1
<#
C1 chunk-boundary test (wasm64, NX_GUEST_PAGED): multi-byte guest accesses and HLE memory/string
helpers split across 64 KiB page-table chunk boundaries.
Usage: powershell -ExecutionPolicy Bypass -File web\c1\run_chunk_boundary_test.ps1
#>
param(
    [string]$Repo = "",
    [string]$Emsdk = "C:\Users\Hikari\emsdk",
    [string]$Chrome = "C:\Program Files\Google\Chrome\Application\chrome.exe",
    [int]$Port = 8799
)
$ErrorActionPreference = "Stop"
if (-not $Repo) { $Repo = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path }
Set-Location $Repo
$workRel = "work/web-c1"
$work = Join-Path $Repo $workRel
New-Item -ItemType Directory -Force -Path $work | Out-Null
$flags = "-std=c++20 -O2 -fno-exceptions -fno-rtti -fno-strict-aliasing -ffp-contract=off -DNX_GUEST_PAGED " +
         "-sMEMORY64=1 -sALLOW_MEMORY_GROWTH=1 -sMAXIMUM_MEMORY=4294967296 -pthread -sPROXY_TO_PTHREAD=1 -sENVIRONMENT=web -sEXIT_RUNTIME=1 " +
         "-I engine/fefw-recomp/runtime/include -I engine/fefw-recomp/recomp/include"
$src = "web/c1/chunk_boundary_test.cpp engine/fefw-recomp/runtime/src/platform/web/platform_web.cpp"
Write-Host "== building chunk boundary test wasm64 =="
$cmd = "call `"$Emsdk\emsdk_env.bat`" >nul 2>&1 && em++ $flags $src -o $workRel/chunk_boundary_test.html 2>&1"
cmd /c $cmd | ForEach-Object { Write-Host $_ }
if ($LASTEXITCODE -ne 0) { throw "em++ failed" }

$venvPy = Join-Path $Repo "work\web-c0\venv\Scripts\python.exe"
if (-not (Test-Path $venvPy)) { $venvPy = "python" }
$server = Start-Process -FilePath $venvPy -ArgumentList @("web/c0/serve.py", $workRel, "$Port") `
    -PassThru -WindowStyle Hidden -RedirectStandardOutput "$work\server-chunk.out" -RedirectStandardError "$work\server-chunk.err"
try {
    for ($i = 0; $i -lt 30; $i++) {
        try { $c = [System.Net.Sockets.TcpClient]::new(); $c.Connect("127.0.0.1", $Port); $c.Dispose(); break } catch { Start-Sleep -Milliseconds 150 }
    }
    Write-Host "== Chrome probe: chunk boundary test =="
    $out = & node "web/c0/chrome_probe.mjs" "http://127.0.0.1:$Port/chunk_boundary_test.html" $Chrome 30000 "C1 CHUNK BOUNDARY DONE" 2>&1
    $out | Set-Content -Path "$workRel/chunk_boundary.out"
    $out | ForEach-Object { Write-Host $_ }
    if (($out -join "`n") -notmatch "CHUNK BOUNDARY TEST: PASS") { throw "chunk boundary test failed" }
} finally {
    if ($server -and -not $server.HasExited) { Stop-Process -Id $server.Id -Force -ErrorAction SilentlyContinue }
}
Write-Host "C1 CHUNK BOUNDARY TEST COMPLETE (wasm64, Chrome)"
