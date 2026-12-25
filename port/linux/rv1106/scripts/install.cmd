@echo off
rem SPDX-License-Identifier: MIT
setlocal EnableExtensions DisableDelayedExpansion
cd /d "%~dp0" || exit /b 1
set "PATH=%SystemRoot%\System32;%SystemRoot%;%PATH%"
call :verify sources.txt @URL_SHA@ || goto failed
call :verify SHA256SUMS.txt @SUM_SHA@ || goto failed
for /f "tokens=1-3" %%A in (sources.txt) do (
    if not exist "%%B" (
        echo Fetching %%B
        curl.exe -fsSL --proto =https --retry 2 --max-time 90 -o "%%B.tmp" "%%C" || goto failed
        call :verify "%%B.tmp" %%A || goto failed
        move /y "%%B.tmp" "%%B" >nul || goto failed
    )
)
for /f "tokens=1,2" %%A in (SHA256SUMS.txt) do call :verify "%%B" %%A || goto failed
echo Package verified.
if /i "%~1"=="check" exit /b 0
set "adb=adb.exe"
if exist "platform-tools\adb.exe" set "adb=platform-tools\adb.exe"
"%adb%" -d get-state | findstr.exe /x "device" >nul || goto missing
echo Install Xiaotai on ONE freshly flashed Pico Ultra W eMMC 250607.
echo Next boot will disable factory logins, SMB, RTSP, test sound and duplicate NTP.
choice /C YN /N /M "Install now? [Y/N] "
if errorlevel 2 exit /b 1
if not errorlevel 1 exit /b 1
set "stage=/userdata/xt-usb.%RANDOM%%RANDOM%"
"%adb%" -d shell "tr -d '\000' < /proc/device-tree/model | grep -qxE 'Luckfox Pico Ultra( W)?' && tr '\000' '\n' < /proc/device-tree/compatible | grep -qxE 'rockchip,rv1106(g3)?' && grep -qx MMC /sys/block/mmcblk0/device/type && grep -q ' /userdata ext4 ' /proc/mounts && test ! -e /userdata/luckfox-tirtc && mkdir -m 700 %stage% && echo XT_READY" | findstr.exe /b "XT_READY" >nul || goto mismatch
"%adb%" -d push app.tar stock.sha256 install-stock.sh config_aivqe.json cacert.pem MPL-2.0.txt SHA256SUMS.txt %stage%/ || goto cleanup
"%adb%" -d shell sh %stage%/install-stock.sh > install.log 2>&1
type install.log
findstr.exe /b "XIAOTAI_INSTALL_OK" install.log >nul || goto cleanup
call :tidy
echo Success. Disconnect USB, then power the board on normally without BOOT.
pause
exit /b 0

:verify
certutil.exe -hashfile "%~1" SHA256 | findstr.exe /i /x "%~2" >nul && exit /b 0
echo Verification failed for %~1
exit /b 1

:tidy
"%adb%" -d shell "cd %stage% && rm -f app.tar stock.sha256 install-stock.sh config_aivqe.json cacert.pem MPL-2.0.txt SHA256SUMS.txt && cd /userdata && rmdir %stage%"
exit /b %errorlevel%

:missing
echo Connect one USB device in normal mode. Place platform-tools beside install.cmd.
goto failed
:mismatch
echo Check the board model and partitions. Use the upgrade guide for an existing installation.
goto failed
:cleanup
call :tidy
:failed
echo Stopped. Check the first error above before retrying.
if /i not "%~1"=="check" pause
exit /b 1
