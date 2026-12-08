@echo off
call "C:\Program Files (x86)\Microsoft Visual Studio\2019\Community\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
set "CM=C:\Program Files (x86)\Microsoft Visual Studio\2017\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
set "PATH=C:\Program Files (x86)\Microsoft Visual Studio\2017\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja;%PATH%"
"%CM%" -S C:\pes6\work\win\zlib-src -B C:\pes6\work\win\zlib-build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=cl -DCMAKE_INSTALL_PREFIX=C:\pes6\work\win\zlib-install || exit /b 1
ninja -C C:\pes6\work\win\zlib-build install || exit /b 1
