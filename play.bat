@echo off
rem Khởi chạy EmblemWeave ẩn: không có cửa sổ console nào để bấm nhầm (QuickEdit "Select" sẽ treo script).
rem Dùng: double-click play.bat (tuỳ chọn: play.bat -AutoStart). Nếu lỗi sẽ hiện hộp thoại thông báo.
start "" powershell -NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File "%~dp0web\c1\play_emblemweave.ps1" %*
