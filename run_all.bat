@echo off
rem Runs every case, each in its own process. Works in this folder after build.bat, or in prebuilt.
cd /d "%~dp0"
for %%e in (A_ConstantBias32 A_ConstantBias16 A_BufferBias32 A_ConstantPlusZero32 B_MultiplyThenAdd B_MultiplyAdd B_PlainLoops) do (
  echo ==== %%e
  .\repro.exe %%e.cso
)
