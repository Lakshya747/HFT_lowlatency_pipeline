@echo off
setlocal enabledelayedexpansion

echo ===================================================
echo     C++ Low-Latency Pipeline Build Script
echo ===================================================
echo.

:: Search inside WinGet local packages directory dynamically
for /d %%D in ("%USERPROFILE%\AppData\Local\Microsoft\WinGet\Packages\MartinStorsjo.LLVM-MinGW.UCRT_*") do (
    for /d %%S in ("%%D\llvm-mingw-*") do (
        if exist "%%S\bin\clang++.exe" (
            echo [INFO] Detected WinGet LLVM-MinGW at: %%S\bin
            set "PATH=%%S\bin;!PATH!"
            goto :compiler_found
        )
    )
)

:: Define common compiler paths to search (e.g. LLVM-MinGW, MSYS2, standard LLVM)
set "SEARCH_PATHS="
set "SEARCH_PATHS=!SEARCH_PATHS!;C:\Program Files\LLVM-MinGW\bin"
set "SEARCH_PATHS=!SEARCH_PATHS!;%USERPROFILE%\AppData\Local\Programs\LLVM-MinGW\bin"
set "SEARCH_PATHS=!SEARCH_PATHS!;C:\msys64\mingw64\bin"
set "SEARCH_PATHS=!SEARCH_PATHS!;C:\msys64\ucrt64\bin"
set "SEARCH_PATHS=!SEARCH_PATHS!;C:\Program Files\LLVM\bin"

:: Search and prepend to PATH if found
for %%P in (!SEARCH_PATHS!) do (
    if exist "%%P\clang++.exe" (
        echo [INFO] Detected compiler at: %%P
        set "PATH=%%P;!PATH!"
        goto :compiler_found
    )
    if exist "%%P\g++.exe" (
        echo [INFO] Detected compiler at: %%P
        set "PATH=%%P;!PATH!"
        goto :compiler_found
    )
)

:compiler_found

:: Check which compiler is available in the current PATH environment
set COMPILER=none
where clang++ >nul 2>nul
if !errorlevel! equ 0 (
    set COMPILER=clang++
    goto :compile
)
where g++ >nul 2>nul
if !errorlevel! equ 0 (
    set COMPILER=g++
    goto :compile
)
where cl >nul 2>nul
if !errorlevel! equ 0 (
    set COMPILER=msvc
    goto :compile
)

echo [WARNING] No C++ compiler (clang++, g++, or cl.exe) was found in your PATH.
echo.
echo Note: Installing 'LLVM.LLVM' only installs the front-end. It does not
echo include the C++ standard library or Windows SDK headers (like winsock2.h).
echo.
echo RECOMMENDED FIX:
echo Install the self-contained LLVM MinGW package (contains all headers):
echo   winget install MartinStorsjo.LLVM-MinGW.UCRT
echo.
echo Alternatively, install Visual Studio Community 2022 (with C++ workload).
echo.
echo Remember to restart your terminal after installation!
pause
exit /b 1

:compile
echo [INFO] Using compiler: %COMPILER%

:: Try CMake first if available
where cmake >nul 2>nul
if !errorlevel! equ 0 (
    echo [INFO] Found CMake. Building with CMake...
    if not exist build mkdir build
    cd build
    if "%COMPILER%"=="clang++" (
        cmake -G "MinGW Makefiles" -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_BUILD_TYPE=Release ..
    ) else if "%COMPILER%"=="g++" (
        cmake -G "MinGW Makefiles" -DCMAKE_CXX_COMPILER=g++ -DCMAKE_BUILD_TYPE=Release ..
    ) else (
        cmake -G "Visual Studio 17 2022" -A x64 ..
    )
    if !errorlevel! equ 0 (
        cmake --build . --config Release
        if !errorlevel! equ 0 (
            echo.
            echo [SUCCESS] Build completed successfully via CMake!
            cd ..
            pause
            exit /b 0
        )
    )
    echo [WARNING] CMake build failed. Trying direct compilation fallback...
    cd ..
)

:: Direct compilation fallback (Header-only project allows compiling main.cpp directly)
echo [INFO] Attempting direct single-file compilation...
if "%COMPILER%"=="clang++" (
    clang++ -O3 -std=c++20 main.cpp -o low_latency_pipeline.exe -lws2_32
) else if "%COMPILER%"=="g++" (
    g++ -O3 -std=c++20 main.cpp -o low_latency_pipeline.exe -lws2_32
) else if "%COMPILER%"=="msvc" (
    cl /EHsc /O2 /std:c++20 main.cpp /Fe:low_latency_pipeline.exe ws2_32.lib
)

if !errorlevel! equ 0 (
    echo.
    echo [SUCCESS] Direct compilation successful! Created low_latency_pipeline.exe
    pause
    exit /b 0
) else (
    echo [ERROR] Direct compilation failed. Ensure headers like winsock2.h and iostream are available.
    pause
    exit /b 1
)
