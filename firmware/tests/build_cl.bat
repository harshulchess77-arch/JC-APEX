@echo off
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
cl /nologo /EHsc /W3 /std:c++17 test_protocol.cpp /Fe:test_protocol.exe
if %ERRORLEVEL%==0 test_protocol.exe
