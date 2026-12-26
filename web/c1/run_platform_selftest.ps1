#requires -Version 5.1
<#
C1 platform selftest in Chrome:
  1. compiles runtime/src/platform/web/platform_web.cpp with runtime/tests/platform_selftest.cpp
     for wasm32 and wasm64 using Emscripten pthreads
  2. serves work/web-c1 with COOP/COEP (web/c0/serve.py)
  3. runs both pages in headless Chrome (web/c0/chrome_probe.mjs) and checks "0 failure(s)"

Usage (from repository root):
  powershell -ExecutionPolicy Bypass -File web\c1\run_platform_selftest.ps1
#>
param(
    [string]$Repo = "",
    [string]$Emsdk = "C:\Users\Hikari\emsdk",
    [string]$Chrome = "C:\Program Files\Google\Chrome\Application\chrome.exe",
    [int]$Port = 8795
)

$ErrorActionPreference = "Stop"
if (-not $Repo) { $Repo = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path }
Set-Location $Repo
$workRel = "work/web-c1"
$work = Join-Path $Repo $workRel
New-Item -ItemType Directory -Force -Path $work | Out-Null

$include = "-I engine/fefw-recomp/runtime/include"
$sources = "engine/fefw-recomp/runtime/src/platform/web/platform_web.cpp engine/fefw-recomp/runtime/tests/platform_selftest.cpp"
$base = "-std=c++20 -O2 -pthread -sPROXY_TO_PTHREAD=1 -sENVIRONMENT=web -sEXIT_RUNTIME=1 $include $sources"

function Invoke-Emxx([string]$extra, [string]$out) {
    $cmd = "call `"$Emsdk\emsdk_env.bat`" >nul 2>&1 && em++ $base $extra -o $out 2>&1"
    cmd /c $cmd | ForEach-Object { Write-Host $_ }
    if ($LASTEXITCODE -ne 0) { throw "em++ failed: $out" }
}

Write-Host "== building platform selftest wasm32 =="
Invoke-Emxx "" "$workRel/platform_selftest.html"
Write-Host "== building platform selftest wasm64 =="
Invoke-Emxx "-sMEMORY64=1" "$workRel/platform_selftest64.html"

$venvPy = Join-Path $Repo "work\web-c0\venv\Scripts\python.exe"
if (-not (Test-Path $venvPy)) { $venvPy = "python" }
$server = Start-Process -FilePath $venvPy -ArgumentList @("web/c0/serve.py", $workRel, "$Port") `
    -PassThru -WindowStyle Hidden -RedirectStandardOutput "$work\server.out" -RedirectStandardError "$work\server.err"
try {
    for ($i = 0; $i -lt 30; $i++) {
        try {
            $client = [System.Net.Sockets.TcpClient]::new()
            $client.Connect("127.0.0.1", $Port)
            $client.Dispose()
            break
        } catch {
            Start-Sleep -Milliseconds 150
        }
    }
    foreach ($v in @(
        @{ Name = "wasm32"; Page = "platform_selftest.html"; Log = "$workRel/selftest.out" },
        @{ Name = "wasm64"; Page = "platform_selftest64.html"; Log = "$workRel/selftest64.out" }
    )) {
        Write-Host "== Chrome probe: platform selftest $($v.Name) =="
        $url = "http://127.0.0.1:$Port/$($v.Page)"
        $out = & node "web/c0/chrome_probe.mjs" $url $Chrome 45000 "failure(s)" 2>&1
        $out | Set-Content -Path $v.Log
        $out | ForEach-Object { Write-Host $_ }
        $text = $out -join "`n"
        if ($text -notmatch "(?m)^0 failure\(s\)\s*$") { throw "platform selftest $($v.Name) did not report 0 failure(s)" }
    }
} finally {
    if ($server -and -not $server.HasExited) { Stop-Process -Id $server.Id -Force -ErrorAction SilentlyContinue }
}
Write-Host "C1 PLATFORM SELFTEST COMPLETE (wasm32 + wasm64, Chrome)"
