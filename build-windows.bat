@echo off
setlocal

rem Builds the yt-storage command line tool and the Windows GUI application.
rem OpenCV is expected in third_party\opencv (see README).

set ROOT=%~dp0
set OPENCV_DIR=%ROOT%third_party\opencv\build\x64\vc16\lib
set BUILD_DIR=%ROOT%build-win

if not exist "%OPENCV_DIR%\OpenCVConfig.cmake" (
  echo OpenCV not found in "%OPENCV_DIR%".
  echo Download opencv-4.10.0-windows.exe from
  echo https://github.com/opencv/opencv/releases and extract it into third_party
  echo so that third_party\opencv\build\x64\vc16 exists.
  exit /b 1
)

cmake -S "%ROOT%." -B "%BUILD_DIR%" -G "Visual Studio 17 2022" -A x64 -DOpenCV_DIR="%OPENCV_DIR%"
if errorlevel 1 exit /b 1

cmake --build "%BUILD_DIR%" --config Release
if errorlevel 1 exit /b 1

echo.
echo Built:
echo   %BUILD_DIR%\Release\yt-storage.exe       (command line)
echo   %BUILD_DIR%\Release\yt-storage-gui.exe   (GUI)
