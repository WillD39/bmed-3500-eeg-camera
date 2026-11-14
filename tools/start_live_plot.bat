@echo off
rem =============================================================================
rem  Opens the Stage 6 live plot page (stage6_live_plot.html) in your browser.
rem
rem  Chrome and Edge only allow a web page to use a USB serial port when the
rem  page comes from a web address, not from a file opened by double-click. So
rem  this starts a tiny web server that only this computer can reach
rem  (127.0.0.1, nothing is shared on the network), then opens the page.
rem
rem  Leave this window open while you use the page. Close it to stop.
rem =============================================================================
cd /d "%~dp0"
set PORT=8765
set URL=http://localhost:%PORT%/stage6_live_plot.html

rem Use PlatformIO's own Python (installed with PlatformIO), or else "python"
set PY="%USERPROFILE%\.platformio\penv\Scripts\python.exe"
if not exist %PY% set PY=python

echo.
echo  Opening %URL%
echo  Use Google Chrome or Microsoft Edge. If it opened in another browser,
echo  copy that address into Chrome or Edge.
echo  Leave this window open while you use the page. Close it to stop.
echo.

rem Open the browser 2 s from now, once the server below is running
start "" cmd /c "timeout /t 2 /nobreak >nul & start %URL%"

%PY% -m http.server %PORT% --bind 127.0.0.1
echo.
echo  The web server stopped. (If you see an error above, read it, then close this window.)
pause
