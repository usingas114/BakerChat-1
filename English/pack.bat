@echo off
chcp 65001 >nul
setlocal
echo ========================================
echo  BakerChat release packager
echo ========================================

rem Use the folder containing this script as the repository root, so the
rem package can be built from any drive letter.
set "ROOT=%~dp0"
set "DIST=%ROOT%dist"
set "OUT=%ROOT%BakerChat-release"

if not exist "%DIST%\BakerChat.exe" (
    echo [ERROR] "%DIST%\BakerChat.exe" not found. Build the Release configuration first.
    pause
    exit /b 1
)

echo.
echo [1/5] Cleaning the previous package...
if exist "%OUT%" rmdir /S /Q "%OUT%"
mkdir "%OUT%\BakerChat"

echo.
echo [2/5] Copying files...
xcopy /E /I /Y "%DIST%\BakerChat.exe" "%OUT%\BakerChat\" >nul
xcopy /E /I /Y "%DIST%\web" "%OUT%\BakerChat\web\" >nul
xcopy /E /I /Y "%DIST%\prompts" "%OUT%\BakerChat\prompts\" >nul

echo.
echo [3/5] Removing files that must not ship...
del /Q "%OUT%\BakerChat\prompts\*.zip" 2>nul
rmdir /S /Q "%OUT%\BakerChat\prompts\.vscode" 2>nul
rmdir /S /Q "%OUT%\BakerChat\config" 2>nul

echo.
echo [4/5] Copying README...
copy /Y "%ROOT%README.md" "%OUT%\BakerChat\" >nul

echo.
echo [5/5] Packing the zip archive...
powershell -NoProfile -Command "Compress-Archive -Path '%OUT%\BakerChat' -DestinationPath '%OUT%\BakerChat.zip' -Force"

echo.
echo ========================================
echo  Done. Output: %OUT%\BakerChat.zip
echo ========================================
pause
