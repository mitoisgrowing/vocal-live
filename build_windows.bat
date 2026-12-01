@echo off
cd /d "%~dp0"
rem An open app locks the exe and the shortcut would keep launching the old build.
tasklist /fi "imagename eq VOCAL LIVE.exe" | find /i "VOCAL LIVE.exe" >nul && (
  echo Cierra VOCAL LIVE antes de compilar, si no se queda la version vieja.
  exit /b 1
)
cmake -S . -B build -G "Visual Studio 17 2022" -A x64 || goto :err
cmake --build build --config Release --target VocalLive -- /m || goto :err
echo.
echo OK: build\VocalLive_artefacts\Release\VOCAL LIVE.exe
exit /b 0
:err
echo Fallo la compilacion. Pega a Claude el primer "error" del log.
exit /b 1
