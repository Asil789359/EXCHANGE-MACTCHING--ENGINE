@echo off
echo ====================================================
echo      Exchange Matching Engine Build Script (MSVC)
echo ====================================================

:: Initialize MSVC 64-bit environment
echo Initializing Visual Studio Build Tools environment...
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"

if %ERRORLEVEL% NEQ 0 (
    echo Error initializing Visual Studio build tools environment!
    exit /b %ERRORLEVEL%
)

:: Compile the benchmark project
echo Compiling project...
cl.exe /O2 /Ot /std:c++20 /EHsc /W4 /Iinclude src/order_book.cpp src/matching_engine.cpp src/benchmark.cpp /Fe:benchmark.exe

if %ERRORLEVEL% NEQ 0 (
    echo Compilation failed!
    exit /b %ERRORLEVEL%
)

echo.
echo ====================================================
echo Build successful! Executable is: benchmark.exe
echo Run "benchmark.exe" to start benchmarking.
echo ====================================================
