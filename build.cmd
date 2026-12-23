@echo off
rem Compila cada fonte alterada e junta tudo em VictusClip.exe
setlocal enabledelayedexpansion
cd /d "%~dp0"
if not defined LLVM_MINGW set "LLVM_MINGW=%LOCALAPPDATA%\Programs\llvm-mingw"
set "B=%LLVM_MINGW%\bin\x86_64-w64-mingw32"
if not exist third_party\igcl_api.h curl -sfL -o third_party\igcl_api.h https://raw.githubusercontent.com/intel/drivers.gpu.control-library/master/include/igcl_api.h || exit /b 1
if not exist ui\dist\index.html (
  pushd ui
  call npm ci --no-fund --no-audit || exit /b 1
  call npm run build || exit /b 1
  popd
)
if not exist build mkdir build
"%B%-windres.exe" --codepage=65001 -I res res\app.rc build\app.o || exit /b 1
set "OBJ=build\app.o"
for %%f in (main engine grab mp4 color driver stats) do (
  set "OBJ=!OBJ! build\%%f.o"
  "%B%-clang++.exe" -c -std=c++17 -O2 -ffunction-sections -fdata-sections -municode -Wall -Wno-missing-braces -DUNICODE -D_UNICODE -D_WIN32_WINNT=0x0A00 -DNTDDI_VERSION=0x0A00000C src\%%f.cpp -o build\%%f.o || exit /b 1
)
"%B%-clang++.exe" -s -static -municode -mwindows -Wl,--gc-sections %OBJ% -o build\VictusClip.exe ^
  -ld3d11 -ldxgi -ldxguid -lmfplat -lmfuuid -lole32 -loleaut32 -luuid -lavrt -lgdiplus -lgdi32 -luser32 -lshell32 -lshlwapi -ladvapi32 -lwinhttp -lwintrust -lcrypt32 -ldwmapi -lversion -lpdh -lpsapi -lnetapi32 -lruntimeobject || exit /b 1
rem com o app aberto o arquivo fica preso, mas pode ser renomeado
del VictusClip.old.exe >nul 2>nul
if exist VictusClip.exe ren VictusClip.exe VictusClip.old.exe
copy /y build\VictusClip.exe VictusClip.exe >nul || exit /b 1
del VictusClip.old.exe >nul 2>nul
echo OK
exit /b 0
