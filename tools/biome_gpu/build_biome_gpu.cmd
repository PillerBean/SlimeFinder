@echo off
rem Standalone build for the GPU biome-weight feasibility probe.
rem Does NOT touch the app's CMake targets. Output: build_biome_gpu\biome_gpu_probe.exe
setlocal
call "D:\Visual Studio\Visual Studio\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
if errorlevel 1 (
  echo [build] vcvars64 failed
  exit /b 1
)
cd /d "%~dp0..\.."
if not exist build_biome_gpu mkdir build_biome_gpu

cl /nologo /std:c++20 /O2 /EHsc /MD /utf-8 /openmp /D_CRT_SECURE_NO_WARNINGS ^
  /I src /I third_party\cubiomes /I third_party\OpenCL-Headers ^
  tools\biome_gpu\biome_gpu_probe.cpp ^
  src\gpu\ClApi.cpp ^
  src\core\BiomeMap.cpp ^
  src\core\SpawnWeights.cpp ^
  third_party\cubiomes\biomes.c ^
  third_party\cubiomes\biomenoise.c ^
  third_party\cubiomes\generator.c ^
  third_party\cubiomes\layers.c ^
  third_party\cubiomes\noise.c ^
  third_party\cubiomes\util.c ^
  third_party\cubiomes\xrms.c ^
  /Fe:build_biome_gpu\biome_gpu_probe.exe /Fo:build_biome_gpu\ ^
  vcomp.lib version.lib advapi32.lib
exit /b %ERRORLEVEL%
