#requires -Version 5.1
<#
C2 WebGPU probe in Chrome (wasm64, Emscripten pthreads):
  - compiles web/c2/wg_probe.cpp with --use-port=emdawnwebgpu
  - runs with -pthread -sPROXY_TO_PTHREAD=1 -sOFFSCREENCANVAS_SUPPORT=1
    -sOFFSCREENCANVASES_TO_PTHREAD=#canvas (the Emscripten main worker receives the page's canvas as an
    OffscreenCanvas; wg_probe creates instance/adapter/device/surface, clears the canvas in a WebGPU render
    pass and presents it)
  - the shell samples the canvas with drawImage/getImageData and appends the DONE marker with the pixel
Usage: powershell -ExecutionPolicy Bypass -File web\c2\run_webgpu_probe.ps1 [-SkipBuild]
#>
param(
    [string]$Repo = "",
    [string]$Emsdk = "C:\Users\Hikari\emsdk",
    [string]$Chrome = "C:\Program Files\Google\Chrome\Application\chrome.exe",
    [int]$Port = 8822,
    [switch]$SkipBuild
)
$ErrorActionPreference = "Stop"
if (-not $Repo) { $Repo = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path }
Set-Location $Repo
$work = Join-Path $Repo "work\web-c2"
New-Item -ItemType Directory -Force -Path $work | Out-Null
if (-not $SkipBuild) {
    $cmd = "call `"$Emsdk\emsdk_env.bat`" >nul 2>&1 && em++ -std=c++20 -O1 --use-port=emdawnwebgpu -sMEMORY64=1 " +
           "-pthread -sPROXY_TO_PTHREAD=1 -sEXIT_RUNTIME=1 -sOFFSCREENCANVAS_SUPPORT=1 -sOFFSCREENCANVASES_TO_PTHREAD=#canvas " +
           "--pre-js web/c2/wg_pre.js --post-js web/c2/wg_post.js " +
           "--shell-file web/c2/wg_shell.html web/c2/wg_probe.cpp -o work/web-c2/wg_probe.html 2>&1"
    $build = @(cmd /c $cmd)
    $build | Set-Content -Path "$work\wg_probe_build.log"
    if ($LASTEXITCODE -ne 0) { $build | ForEach-Object { Write-Host $_ }; throw "C2 WebGPU probe build failed" }
    Write-Host "== compiled work/web-c2/wg_probe.html =="
}
$py = Join-Path $Repo "work\web-c0\venv\Scripts\python.exe"
if (-not (Test-Path $py)) { throw "missing work\web-c0\venv; run web\c0\run_c0.ps1 first" }
$server = Start-Process -FilePath $py -ArgumentList @("web/c0/serve.py", "work/web-c2", "$Port") `
    -PassThru -WindowStyle Hidden -RedirectStandardOutput "$work\server.out" -RedirectStandardError "$work\server.err"
try {
    for ($i = 0; $i -lt 30; $i++) {
        try { $c = [System.Net.Sockets.TcpClient]::new(); $c.Connect("127.0.0.1", $Port); $c.Dispose(); break } catch { Start-Sleep -Milliseconds 150 }
    }
    $out = @(cmd /c "node web\c0\chrome_probe.mjs http://127.0.0.1:$Port/wg_probe.html `"$Chrome`" 30000 `"C2 WEBGPU CLEAR: DONE`" 2>&1")
    $out | Set-Content -Path "$work\wg_probe.out"
    $out | ForEach-Object { Write-Host $_ }
    $joined = $out -join "`n"
    if ($joined -notmatch "C2 WEBGPU CLEAR: DONE canvas pixel\(40,30\)=\[25,140,64,255\]") {
        Write-Host "C2 WEBGPU PROBE: FAIL (marker or canvas pixel mismatch)"; exit 1
    }
} finally {
    if ($server -and -not $server.HasExited) { Stop-Process -Id $server.Id -Force -ErrorAction SilentlyContinue }
}
Write-Host "C2 WEBGPU PROBE: PASS (wasm64 pthread main worker, OffscreenCanvas WebGPU, clear pixel verified)"
