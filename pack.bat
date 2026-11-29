@echo off
chcp 65001 >nul
setlocal
echo ========================================
echo  BakerChat 打包脚本
echo ========================================

rem 以脚本所在目录为根目录，避免硬编码盘符
set "ROOT=%~dp0"
set "DIST=%ROOT%dist"
set "OUT=%ROOT%BakerChat-release"

if not exist "%DIST%\BakerChat.exe" (
    echo [错误] 未找到 "%DIST%\BakerChat.exe"，请先编译 Release 配置。
    pause
    exit /b 1
)

echo.
echo [1/5] 清理旧包...
if exist "%OUT%" rmdir /S /Q "%OUT%"
mkdir "%OUT%\BakerChat"

echo.
echo [2/5] 复制文件...
xcopy /E /I /Y "%DIST%\BakerChat.exe" "%OUT%\BakerChat\" >nul
xcopy /E /I /Y "%DIST%\web" "%OUT%\BakerChat\web\" >nul
xcopy /E /I /Y "%DIST%\prompts" "%OUT%\BakerChat\prompts\" >nul

echo.
echo [3/5] 清理不需要的文件...
del /Q "%OUT%\BakerChat\prompts\*.zip" 2>nul
rmdir /S /Q "%OUT%\BakerChat\prompts\.vscode" 2>nul
rmdir /S /Q "%OUT%\BakerChat\config" 2>nul

echo.
echo [4/5] 复制 README...
copy /Y "%ROOT%README.md" "%OUT%\BakerChat\" >nul

echo.
echo [5/5] 打包 zip...
powershell -NoProfile -Command "Compress-Archive -Path '%OUT%\BakerChat' -DestinationPath '%OUT%\BakerChat.zip' -Force"

echo.
echo ========================================
echo  打包完成！
echo  输出: %OUT%\BakerChat.zip
echo ========================================
pause
