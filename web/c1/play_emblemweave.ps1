<#
Khởi động EmblemWeave (web build) trong Chrome.

  - Tự bật static server COOP/COEP nếu cổng chưa chạy (dùng lại server đang chạy nếu có).
  - Mở Chrome với WebGPU + high-performance GPU và đặt priority High cho tiến trình Chrome
    (giữ 30 fps: battle map là CPU-bound trên worker chính).
  - Nếu chưa có build (hoặc source shell/presenter mới hơn), tự link lại từ các object đã compile
    bằng web\c1\run_nxrt_lifted_boot.ps1 -SkipBuild.

Cách dùng:
  - Double-click play.bat ở thư mục gốc repo, hoặc:
      powershell -NoProfile -ExecutionPolicy Bypass -File web\c1\play_emblemweave.ps1
  - Tuỳ chọn:
      -AutoStart        vào game thẳng (bỏ qua launcher; thêm ?autostart=1)
      -Port 9390        cổng server nội bộ
      -DebugPort 9942   cổng CDP (dùng cho tool/test)
      -Chrome <path>    đường dẫn chrome.exe
      -RomfsDir <path>  thư mục romfs của bản dump
      -ProfileDir <path> thư mục profile Chrome riêng
      -Rebuild          buộc link lại từ object trước khi chạy
#>
param(
    [int]$Port = 9390,
    [int]$DebugPort = 9942,
    [string]$Chrome = "C:\Program Files\Google\Chrome\Application\chrome.exe",
    [string]$RomfsDir = "",
    [string]$ProfileDir = "",
    [switch]$AutoStart,
    [switch]$Rebuild
)
$ErrorActionPreference = "Stop"
try { [Console]::OutputEncoding = [System.Text.Encoding]::UTF8 } catch {}

function Test-Port([int]$p) {
    try {
        $c = [System.Net.Sockets.TcpClient]::new()
        $iar = $c.BeginConnect("127.0.0.1", $p, $null, $null)
        $ok = $iar.AsyncWaitHandle.WaitOne(250)
        if ($ok -and $c.Connected) { $c.EndConnect($iar); $c.Dispose(); return $true }
        $c.Close(); return $false
    } catch { return $false }
}

try {
    $repo = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
    $work = Join-Path $repo "work\web-c1"
    $venvPy = Join-Path $repo "work\web-c0\venv\Scripts\python.exe"
    $servePy = Join-Path $repo "web\c0\serve.py"
    $html = Join-Path $work "nxrt_lifted_boot.html"
    $wasm = Join-Path $work "nxrt_lifted_boot.wasm"
    $data = Join-Path $work "nxrt_lifted_boot.data"
    $presenterSrc = Join-Path $repo "web\c2\presenter.js"
    $presenterDst = Join-Path $work "presenter.js"
    $shell = Join-Path $repo "web\c2\boot_shell.html"
    $linkSources = @($shell, (Join-Path $repo "web\c2\wg_pre.js"), (Join-Path $repo "web\c2\wg_post.js"),
        (Join-Path $repo "web\c2\save_persist.js"), (Join-Path $repo "web\c1\run_nxrt_lifted_boot.ps1"))

    if (-not (Test-Path $work)) { New-Item -ItemType Directory -Force -Path $work | Out-Null }

    # --- 1. Build / link artefacts -------------------------------------------------------------
    $needLink = $Rebuild -or -not (Test-Path $html) -or -not (Test-Path $wasm) -or -not (Test-Path $data)
    if (-not $needLink) {
        $htmlTime = (Get-Item $html).LastWriteTimeUtc
        foreach ($src in $linkSources) {
            if ((Test-Path $src) -and ((Get-Item $src).LastWriteTimeUtc -gt $htmlTime)) { $needLink = $true; break }
        }
    }
    if (-not $needLink -and (Test-Path $presenterSrc)) {
        if (-not (Test-Path $presenterDst) -or
            (Get-FileHash $presenterSrc -Algorithm SHA256).Hash -ne (Get-FileHash $presenterDst -Algorithm SHA256).Hash) {
            Copy-Item -Force $presenterSrc $presenterDst
        }
    }
    if ($needLink) {
        $mainObjs = @(Get-ChildItem (Join-Path $work "obj-main-paged") -Filter *.o -ErrorAction SilentlyContinue)
        if ($mainObjs.Count -eq 0) {
            throw "Chưa có object đã compile trong work\web-c1\obj-main-paged. Hãy chạy web\c1\run_nxrt_lifted_boot.ps1 một lần để build đầy đủ (cần emsdk + bản dump)."
        }
        Write-Host "== Đang link lại web build từ object có sẵn ==" -ForegroundColor Cyan
        & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $repo "web\c1\run_nxrt_lifted_boot.ps1") -SkipBuild -ProbeTimeoutMs 150 | Out-Null
        if (-not (Test-Path $html) -or -not (Test-Path $wasm)) {
            throw "Link thất bại. Hãy chạy web\c1\run_nxrt_lifted_boot.ps1 để xem log đầy đủ."
        }
    }

    # --- 2. Dump RomFS + shader cache ----------------------------------------------------------
    if (-not $RomfsDir) {
        $cand = Join-Path (Split-Path $repo -Parent) "Fire Emblem Fortune's weave\updates\131072\romfs"
        if (Test-Path $cand) { $RomfsDir = $cand }
        else {
            $cand2 = Join-Path $repo "game\romfs"
            if (Test-Path $cand2) { $RomfsDir = $cand2 }
        }
    }
    if (-not $RomfsDir -or -not (Test-Path $RomfsDir)) {
        throw "Không tìm thấy thư mục romfs của bản dump. Truyền -RomfsDir <đường dẫn> hoặc đặt dump tại '..\Fire Emblem Fortune's weave\updates\131072\romfs'."
    }
    $shaderCache = Join-Path $repo "work\shaders\cache_web"
    New-Item -ItemType Directory -Force -Path $shaderCache | Out-Null

    # --- 3. Local static server ----------------------------------------------------------------
    if (-not (Test-Path $servePy)) { throw "Không tìm thấy web\c0\serve.py" }
    if (Test-Port $Port) {
        Write-Host "Server đã chạy sẵn trên cổng $Port — dùng lại." -ForegroundColor DarkGray
    } else {
        # pythonw (GUI-subsystem) is detached from this console, so the static server survives closing the play.bat window.
        $venvPyw = Join-Path $repo "work\web-c0\venv\Scripts\pythonw.exe"
        $py = if (Test-Path $venvPyw) { $venvPyw } elseif (Test-Path $venvPy) { $venvPy } else { "pythonw" }
        $srvOut = Join-Path $work "play-server.out"
        $srvErr = Join-Path $work "play-server.err"
        Start-Process -FilePath $py -ArgumentList @(
            "`"$servePy`"", "`"$work`"", "$Port", "`"$RomfsDir`"", "`"$shaderCache`""
        ) -WorkingDirectory $repo -WindowStyle Hidden -RedirectStandardOutput $srvOut -RedirectStandardError $srvErr | Out-Null
        $up = $false
        for ($i = 0; $i -lt 50; $i++) { Start-Sleep -Milliseconds 150; if (Test-Port $Port) { $up = $true; break } }
        if (-not $up) {
            $tail = ""
            if (Test-Path $srvErr) { $tail = (Get-Content $srvErr -Tail 5 -ErrorAction SilentlyContinue) -join "`n" }
            throw "Server không khởi động được trên cổng $Port. $tail"
        }
        Write-Host "Đã bật server nội bộ: http://127.0.0.1:$Port" -ForegroundColor DarkGray
    }

    # --- 4. Chrome -----------------------------------------------------------------------------
    if (-not (Test-Path $Chrome)) {
        $alt = "${env:ProgramFiles(x86)}\Google\Chrome\Application\chrome.exe"
        if (Test-Path $alt) { $Chrome = $alt } else { throw "Không tìm thấy chrome.exe. Truyền -Chrome <đường dẫn>." }
    }
    if (-not $ProfileDir) { $ProfileDir = Join-Path $work "play-profile" }
    New-Item -ItemType Directory -Force -Path $ProfileDir | Out-Null
    $url = "http://127.0.0.1:$Port/nxrt_lifted_boot.html"
    if ($AutoStart) { $url += "?autostart=1" }

    $args = @(
        "--user-data-dir=`"$ProfileDir`"",
        "--no-first-run", "--no-default-browser-check",
        "--enable-unsafe-webgpu", "--force_high_performance_gpu",
        "--disable-background-timer-throttling",
        "--disable-renderer-backgrounding",
        "--disable-backgrounding-occluded-windows",
        "--autoplay-policy=no-user-gesture-required",
        "--remote-debugging-port=$DebugPort",
        "--window-size=1400,900", "--start-maximized",
        "`"$url`""
    )
    Start-Process -FilePath $Chrome -ArgumentList $args | Out-Null

    # Match foreground/full-turbo behaviour: raise this profile's Chrome processes to High priority.
    $profLeaf = Split-Path $ProfileDir -Leaf
    for ($i = 0; $i -lt 15; $i++) {
        Start-Sleep -Milliseconds 500
        $found = $false
        Get-CimInstance Win32_Process -Filter "Name='chrome.exe'" -ErrorAction SilentlyContinue |
            Where-Object { $_.CommandLine -and $_.CommandLine -like "*$profLeaf*" } |
            ForEach-Object {
                $found = $true
                try {
                    $gp = Get-Process -Id $_.ProcessId -ErrorAction Stop
                    if ($gp.PriorityClass -ne 'High') { $gp.PriorityClass = 'High' }
                } catch {}
            }
        if ($found -and $i -ge 3) { break }
    }

    Write-Host ""
    Write-Host "EmblemWeave đang mở trong Chrome:" -ForegroundColor Green
    Write-Host "  $url"
    Write-Host "  Profile : $ProfileDir"
    Write-Host "  Server  : http://127.0.0.1:$Port (log: work\web-c1\play-server.err)"
    Write-Host ""
    Write-Host "Mẹo:" -ForegroundColor Yellow
    Write-Host "  - Nhấn 'Chơi ngay' ở màn hình chính để vào game; F1 mở menu cài đặt / phím bấm trong game."
    Write-Host "  - Cắm sạc và bật Windows Power mode = Best performance để giữ 30 fps ổn định."
    Write-Host "  - Lần đầu load wasm hơi lâu (~40-60 giây); trạng thái ở thẻ bên phải sẽ báo 'Sẵn sàng'."
} catch {
    $msg = "LỖI: " + $_.Exception.Message
    if ($Host.Name -and -not [Console]::IsOutputRedirected) { Write-Host $msg -ForegroundColor Red }
    try {
        Add-Type -AssemblyName System.Windows.Forms
        [System.Windows.Forms.MessageBox]::Show($msg, 'EmblemWeave', [System.Windows.Forms.MessageBoxButtons]::OK, [System.Windows.Forms.MessageBoxIcon]::Error) | Out-Null
    } catch {}
    exit 1
}
