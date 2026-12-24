@echo off
rem Builds repro.exe and compiles every entry point of shaders_bias.hlsl to .cso (+ DXIL disassembly).
rem Run from an "x64 Native Tools Command Prompt for VS". Needs DXC 1.10.2611 (dxc.exe in this folder or on PATH)
rem and D3D12Core.dll from the Agility SDK 1.621.0 next to repro.exe (a copy is in prebuilt).
setlocal
cd /d "%~dp0"
set "DXC=dxc"
if exist "%~dp0dxc.exe" set "DXC=%~dp0dxc.exe"
if not exist D3D12Core.dll copy prebuilt\D3D12Core.dll . >nul
cl /nologo /EHsc /O2 /std:c++17 repro.cpp d3d12.lib dxgi.lib /Fe:repro.exe || exit /b 1
for %%e in (A_ConstantBias32 A_ConstantBias16 A_BufferBias32 A_ConstantPlusZero32 B_MultiplyThenAdd B_MultiplyAdd B_PlainLoops) do "%DXC%" -T cs_6_10 -E %%e -HV 2021 -enable-16bit-types -O3 shaders_bias.hlsl -Fo %%e.cso -Fc %%e.dxil.txt || exit /b 1
echo Build OK.
