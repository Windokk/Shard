@echo off
REM Configure the build (usage: build.bat [Debug|Release|RelWithDebInfo] - omit to keep the build folder's current type)
set BUILD_TYPE_ARG=
if not "%~1"=="" set BUILD_TYPE_ARG=-DCMAKE_BUILD_TYPE=%~1
cmake -S . -B build -G "MinGW Makefiles" %BUILD_TYPE_ARG% -D CMAKE_C_COMPILER=gcc -D CMAKE_CXX_COMPILER=g++
IF %ERRORLEVEL% NEQ 0 (
    echo [ERROR] CMake configuration failed.
    exit /b %ERRORLEVEL%
)

cd build

REM Build the project
cmake --build . -j %NUMBER_OF_PROCESSORS%
IF %ERRORLEVEL% NEQ 0 (
    echo [ERROR] Build failed.
    exit /b %ERRORLEVEL%
)

REM Run the editor only if build succeeded
echo [INFO] Build succeeded. Starting editor...
start "" ./ShardEditor.exe --game plugins/game/bin/windows-x86_64/libGameModule.dll --project ..\\example_project\\example_project.json --api vulkan --vsync 0