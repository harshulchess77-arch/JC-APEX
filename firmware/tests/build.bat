@echo off
rem Build script for JC-APEX host-side tests on Windows (MSVC or GCC)
where cl >nul 2>&1
if %ERRORLEVEL% == 0 (
    echo Building with MSVC cl.exe...
    cl /nologo /EHsc /W4 /WX /std:c++17 test_protocol.cpp /Fe:test_protocol.exe
    if %ERRORLEVEL% == 0 (
        test_protocol.exe
    )
    exit /b %ERRORLEVEL%
)

if exist "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" (
    echo Initializing MSVC from VS2022 Community...
    call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
    cl /nologo /EHsc /W4 /WX /std:c++17 test_protocol.cpp /Fe:test_protocol.exe
    if %ERRORLEVEL% == 0 (
        test_protocol.exe
    )
    exit /b %ERRORLEVEL%
)

where g++ >nul 2>&1
if %ERRORLEVEL% == 0 (
    echo Building with g++...
    g++ -O2 -Wall -Wextra -Werror -std=c++17 test_protocol.cpp -o test_protocol.exe
    if %ERRORLEVEL% == 0 (
        test_protocol.exe
    )
    exit /b %ERRORLEVEL%
)

echo Error: Neither cl.exe nor g++ found in PATH.
exit /b 1

