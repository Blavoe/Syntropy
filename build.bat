@echo off
setlocal
cd /d "%~dp0"
cmake --preset windows-x64 || exit /b 1
cmake --build --preset windows-x64 --parallel || exit /b 1
cmake --install build/windows-x64 --config Release --component SyntropyRuntime --prefix dist || exit /b 1
echo built dist\Syntropy.dll
