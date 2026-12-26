#requires -Version 5.1
<#
C1 guest-data test:
  1. generates work/web-c1/rtld_image.inc from the user's dump (relocated rtld guest image)
  2. compiles web/c1/guest_data_test.cpp + lifted rtld (original base 0x7700000000) with
     NX_GUEST_TRANSLATED for wasm32 and wasm64
  3. serves work/web-c1 with COOP/COEP and runs both in headless Chrome, expecting the lifted
     rtld+0x1c64 function to change guest data[0x7700010000] from 0 to 1 with no traps

Usage: powershell -ExecutionPolicy Bypass -File web\c1\run_guest_data_test.ps1
#>
param(
    [string]$Repo = "",
    [string]$Dump = "C:\Users\Hikari\Desktop\fire_embled\Fire Emblem Fortune's weave\updates\131072",
    [string]$Emsdk = "C:\Users\Hikari\emsdk",
    [string]$Chrome = "C:\Program Files\Google\Chrome\Application\chrome.exe",
    [int]$Port = 8798
)

$ErrorActionPreference = "Stop"
if (-not $Repo) { $Repo = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path }
Set-Location $Repo
$workRel = "work/web-c1"
$work = Join-Path $Repo $workRel
New-Item -ItemType Directory -Force -Path $work | Out-Null

$venvPy = Join-Path $Repo "work\web-c0\venv\Scripts\python.exe"
if (-not (Test-Path $venvPy)) {
    $pyRoot = Get-ChildItem (Join-Path $Emsdk "python") -Directory | Sort-Object Name -Descending | Select-Object -First 1
    $emsdkPy = Join-Path $pyRoot.FullName "python.exe"
    New-Item -ItemType Directory -Force -Path (Join-Path $Repo "work\web-c0") | Out-Null
    & $emsdkPy -m venv (Join-Path $Repo "work\web-c0\venv")
    & $venvPy -m pip install --disable-pip-version-check -r (Join-Path $Repo "engine\fefw-recomp\recomp\requirements-player.txt")
    if ($LASTEXITCODE -ne 0) { throw "pip install failed" }
}
$rtldPath = Join-Path $Dump "exefs\rtld"
if (-not (Test-Path $rtldPath)) { throw "rtld not found at $rtldPath" }
& $venvPy "web/c1/make_rtld_image.py" $rtldPath "$workRel\rtld_image.inc"
if ($LASTEXITCODE -ne 0) { throw "make_rtld_image.py failed" }

$src = "work$([IO.Path]::DirectorySeparatorChar)web-c0$([IO.Path]::DirectorySeparatorChar)lift$([IO.Path]::DirectorySeparatorChar)rtld-orig"
# Prefer the original-base lifter output produced by web/c0/run_c0.ps1; fall back to work/web-c0/lift/rtld.
if (-not (Test-Path "$src\module_rtld.cpp")) {
    $src = "work/web-c0/lift/rtld"
    if (-not (Test-Path "$src\module_rtld.cpp")) {
        throw "lifted rtld not found; run web\c0\run_c0.ps1 first (lifts rtld at 0x7700000000)"
    }
}
$flags = "-std=c++20 -O2 -fno-exceptions -fno-rtti -fno-strict-aliasing -ffp-contract=off -DNX_GUEST_TRANSLATED " +
         "-I engine/fefw-recomp/recomp/include -I work/web-c1 -pthread -sPROXY_TO_PTHREAD=1 -sENVIRONMENT=web -sEXIT_RUNTIME=1"
$sources = "web/c1/guest_data_test.cpp $src/c_000.cpp $src/c_001.cpp $src/module_rtld.cpp"

function Invoke-Emxx([string]$extra, [string]$out) {
    $cmd = "call `"$Emsdk\emsdk_env.bat`" >nul 2>&1 && em++ $flags $extra $sources -o $out 2>&1"
    cmd /c $cmd | ForEach-Object { Write-Host $_ }
    if ($LASTEXITCODE -ne 0) { throw "em++ failed: $out" }
}
Write-Host "== building guest-data test wasm32 =="
Invoke-Emxx "" "$workRel/guest_data_test.html"
Write-Host "== building guest-data test wasm64 =="
Invoke-Emxx "-sMEMORY64=1" "$workRel/guest_data_test64.html"

$server = Start-Process -FilePath $venvPy -ArgumentList @("web/c0/serve.py", $workRel, "$Port") `
    -PassThru -WindowStyle Hidden -RedirectStandardOutput "$work\server-data.out" -RedirectStandardError "$work\server-data.err"
try {
    for ($i = 0; $i -lt 30; $i++) {
        try {
            $client = [System.Net.Sockets.TcpClient]::new()
            $client.Connect("127.0.0.1", $Port)
            $client.Dispose()
            break
        } catch { Start-Sleep -Milliseconds 150 }
    }
    foreach ($v in @(
        @{ Name = "wasm32"; Page = "guest_data_test.html"; Log = "$workRel/guest_data.out" },
        @{ Name = "wasm64"; Page = "guest_data_test64.html"; Log = "$workRel/guest_data64.out" }
    )) {
        Write-Host "== Chrome probe: guest-data test $($v.Name) =="
        $out = & node "web/c0/chrome_probe.mjs" "http://127.0.0.1:$Port/$($v.Page)" $Chrome 30000 "C1 GUEST DATA DONE" 2>&1
        $out | Set-Content -Path $v.Log
        $out | ForEach-Object { Write-Host $_ }
        if (($out -join "`n") -notmatch "GUEST DATA TEST: PASS") { throw "guest-data test $($v.Name) failed" }
    }
} finally {
    if ($server -and -not $server.HasExited) { Stop-Process -Id $server.Id -Force -ErrorAction SilentlyContinue }
}
Write-Host "C1 GUEST DATA TEST COMPLETE (wasm32 + wasm64, Chrome)"
