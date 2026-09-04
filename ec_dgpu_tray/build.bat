@echo off
setlocal
cd /d "%~dp0"

where gcc >nul 2>&1
if not errorlevel 1 goto :build_gcc

where clang >nul 2>&1
if not errorlevel 1 goto :build_clang

where cl >nul 2>&1
if not errorlevel 1 goto :build_msvc

echo No supported C compiler was found. Use a MinGW/LLVM or Visual Studio developer prompt.
exit /b 1

:build_gcc
where windres >nul 2>&1
if errorlevel 1 (
    echo windres was not found; the executable will use the runtime administrator check only.
    gcc -std=c11 -O2 -Wall -Wextra -municode -mwindows -DUNICODE -D_UNICODE ec_dgpu_tray.c -o AiStoneDgpuTray.exe -lole32 -loleaut32 -lwbemuuid -lshell32 -luser32 -ladvapi32 -lcomctl32
) else (
    windres ec_dgpu_tray.rc -O coff -o ec_dgpu_tray_res.o
    if errorlevel 1 exit /b 1
    gcc -std=c11 -O2 -Wall -Wextra -municode -mwindows -DUNICODE -D_UNICODE ec_dgpu_tray.c ec_dgpu_tray_res.o -o AiStoneDgpuTray.exe -lole32 -loleaut32 -lwbemuuid -lshell32 -luser32 -ladvapi32 -lcomctl32
)
if errorlevel 1 exit /b 1
goto :success

:build_clang
where windres >nul 2>&1
if errorlevel 1 (
    echo windres was not found; the executable will use the runtime administrator check only.
    clang -std=c11 -O2 -Wall -Wextra -municode -mwindows -DUNICODE -D_UNICODE ec_dgpu_tray.c -o AiStoneDgpuTray.exe -lole32 -loleaut32 -lwbemuuid -lshell32 -luser32 -ladvapi32 -lcomctl32
) else (
    windres ec_dgpu_tray.rc -O coff -o ec_dgpu_tray_res.o
    if errorlevel 1 exit /b 1
    clang -std=c11 -O2 -Wall -Wextra -municode -mwindows -DUNICODE -D_UNICODE ec_dgpu_tray.c ec_dgpu_tray_res.o -o AiStoneDgpuTray.exe -lole32 -loleaut32 -lwbemuuid -lshell32 -luser32 -ladvapi32 -lcomctl32
)
if errorlevel 1 exit /b 1
goto :success

:build_msvc
where rc >nul 2>&1
if not errorlevel 1 (
    rc /nologo ec_dgpu_tray.rc
    if errorlevel 1 exit /b 1
    cl /nologo /O2 /W4 /DUNICODE /D_UNICODE /D_CRT_SECURE_NO_WARNINGS ec_dgpu_tray.c ec_dgpu_tray.res /link /SUBSYSTEM:WINDOWS ole32.lib oleaut32.lib wbemuuid.lib shell32.lib user32.lib advapi32.lib comctl32.lib /OUT:AiStoneDgpuTray.exe
) else (
    echo rc.exe was not found; the executable will use the runtime administrator check only.
    cl /nologo /O2 /W4 /DUNICODE /D_UNICODE /D_CRT_SECURE_NO_WARNINGS ec_dgpu_tray.c /link /SUBSYSTEM:WINDOWS ole32.lib oleaut32.lib wbemuuid.lib shell32.lib user32.lib advapi32.lib comctl32.lib /OUT:AiStoneDgpuTray.exe
)
if errorlevel 1 exit /b 1

:success
echo Built AiStoneDgpuTray.exe
exit /b 0
