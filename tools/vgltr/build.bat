@echo off
call "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
cd /d "%~dp0"
cl /nologo /O1 /TC /std:c11 /FIcompat.h /I. /Iinc /c utils\glsl_utils.c /Fo:glsl_utils.obj || exit /b 1
cl /nologo /O1 /EHsc /std:c++17 /FIcompat.h /I. /Iinc /c utils\preprocessor\preprocessor.cpp utils\preprocessor\expression.cpp main.cpp || exit /b 1
link /nologo glsl_utils.obj preprocessor.obj expression.obj main.obj /out:vgltr.exe
