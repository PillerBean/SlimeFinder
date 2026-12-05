@echo off
rem Manual build for research probes (not part of the CMake targets, to avoid conflicts).
setlocal
call "D:\Visual Studio\Visual Studio\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
if errorlevel 1 echo [build] vcvars64 failed & exit /b 1
set "PATH=C:\Qt\Tools\Ninja;D:\Visual Studio\Visual Studio\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin;%PATH%"
cd /d "%~dp0..\.."
if not exist build\slime_core.lib (
  echo [build] build\slime_core.lib missing; run cmake build first
  exit /b 1
)
cl /nologo /std:c++20 /O2 /EHsc /MD /utf-8 /I src ^
  tools\bench\multi_farm_brute_bench.cpp ^
  build\slime_core.lib build\slime_gpu.lib build\cubiomes.lib build\zstd.lib ^
  vcomp.lib psapi.lib advapi32.lib version.lib ^
  /link /OUT:build\multi_farm_brute_bench.exe
exit /b %ERRORLEVEL%
