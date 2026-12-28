@echo off
setlocal EnableExtensions

set "ROOT=%~dp0"
if "%ROOT:~-1%"=="\" set "ROOT=%ROOT:~0,-1%"

set "BUILD_DIR=%ROOT%\build-tests"
if not "%~1"=="" set "BUILD_DIR=%~f1"

set "GENERATOR="
if not "%CMAKE_GENERATOR%"=="" set "GENERATOR=-G %CMAKE_GENERATOR%"

set "BUILD_CONFIG=Release"
if not "%CMAKE_BUILD_CONFIG%"=="" set "BUILD_CONFIG=%CMAKE_BUILD_CONFIG%"

if not exist "%BUILD_DIR%\CMakeCache.txt" (
    echo [configure] %BUILD_DIR%
    cmake -S "%ROOT%" -B "%BUILD_DIR%" %GENERATOR% -DLIGHTFEATHER_ENGINE_BUILD_TESTS=ON %CMAKE_CONFIGURE_ARGS%
    if errorlevel 1 exit /b %errorlevel%
)

echo [build]
cmake --build "%BUILD_DIR%" --config "%BUILD_CONFIG%" %CMAKE_BUILD_ARGS%
if errorlevel 1 exit /b %errorlevel%

echo [test]
ctest --test-dir "%BUILD_DIR%" -C "%BUILD_CONFIG%" --output-on-failure %CTEST_ARGS%
exit /b %errorlevel%
