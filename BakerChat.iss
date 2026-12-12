; BakerChat 安装包脚本（Inno Setup 7）
; 说明：源路径均相对于本 .iss 所在目录（仓库根）。
;       dist\config（API 密钥 settings.dat）与各类本机构建/编辑器文件不入包。

[Setup]
AppId={{8C4E1A72-3B9D-4E6A-9F1B-2D7C5E8A4B63}
AppName=BakerChat
AppVersion=1.1.3
AppPublisher=usingas114
AppPublisherURL=https://github.com/usingas114/BakerChat-1
AppSupportURL=https://github.com/usingas114/BakerChat-1/issues
AppUpdatesURL=https://github.com/usingas114/BakerChat-1/releases
DefaultDirName={localappdata}\BakerChat
DefaultGroupName=BakerChat
UninstallDisplayIcon={app}\BakerChat.exe
OutputDir=output
OutputBaseFilename=BakerChat_Setup_v1.1.3
SetupIconFile=incon.ico
Compression=lzma2
SolidCompression=yes
PrivilegesRequired=lowest
ArchitecturesInstallIn64BitMode=x64compatible
ArchitecturesAllowed=x64compatible
WizardStyle=modern

[Languages]
Name: "chinesesimplified"; MessagesFile: "compiler:Languages\ChineseSimplified.isl"

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"

[Files]
; ---------- 运行时 ----------
Source: "dist\BakerChat.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "dist\web\*"; DestDir: "{app}\web"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "dist\prompts\*"; DestDir: "{app}\prompts"; Flags: ignoreversion recursesubdirs createallsubdirs

; ---------- 源码 ----------
Source: "BakerChat\*"; DestDir: "{app}\src\BakerChat"; \
    Flags: ignoreversion recursesubdirs createallsubdirs; \
    Excludes: "*.user,obj\*,.vs\*,.vscode\*"
Source: "BakerChat.sln"; DestDir: "{app}\src"; Flags: ignoreversion
Source: "README.md"; DestDir: "{app}\src"; Flags: ignoreversion
Source: "LICENSE"; DestDir: "{app}\src"; Flags: ignoreversion
Source: ".gitattributes"; DestDir: "{app}\src"; Flags: ignoreversion
Source: ".gitignore"; DestDir: "{app}\src"; Flags: ignoreversion
Source: "pack.bat"; DestDir: "{app}\src"; Flags: ignoreversion
Source: "pacong.spec"; DestDir: "{app}\src"; Flags: ignoreversion
Source: "incon.ico"; DestDir: "{app}\src"; Flags: ignoreversion

; ---------- 设置页图标 ----------
Source: "incon.ico"; DestDir: "{app}"; Flags: ignoreversion

[Dirs]
; 只创建空目录，绝不携带 dist\config 下的密钥文件
Name: "{app}\config"

[Icons]
Name: "{group}\BakerChat"; Filename: "{app}\BakerChat.exe"; IconFilename: "{app}\incon.ico"
Name: "{group}\源码目录"; Filename: "{app}\src"
Name: "{group}\卸载 BakerChat"; Filename: "{uninstallexe}"
Name: "{autodesktop}\BakerChat"; Filename: "{app}\BakerChat.exe"; IconFilename: "{app}\incon.ico"; Tasks: desktopicon

[Run]
Filename: "{app}\BakerChat.exe"; Description: "{cm:LaunchProgram,BakerChat}"; \
    Flags: nowait postinstall skipifsilent
