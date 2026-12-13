@echo off
rem Local Windows build with the Visual Studio Build Tools: configure, build, test.
call "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
set PATH=C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin;C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja;%PATH%
cmake -S . -B build-msvc -G Ninja -DCMAKE_BUILD_TYPE=Release || exit /b 1
cmake --build build-msvc || exit /b 1
ctest --test-dir build-msvc --output-on-failure %*
