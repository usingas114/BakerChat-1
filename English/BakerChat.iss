; BakerChat installer script (Inno Setup 7)
; All source paths are relative to the repository root (the folder containing
; this .iss file).
; dist\config (API key / settings.dat) and local build or editor files are
; intentionally not packaged.

[Setup]
AppId={{8C4E1A72-3B9D-4E6A-9F1B-2D7C5E8A4B63}
AppName=BakerChat
AppVersion=1.1.4
AppVerName=BakerChat 1.1.4 (English)
AppPublisher=usingas114
AppPublisherURL=https://github.com/usingas114/BakerChat-1
AppSupportURL=https://github.com/usingas114/BakerChat-1/issues
AppUpdatesURL=https://github.com/usingas114/BakerChat-1/releases
DefaultDirName={localappdata}\BakerChat
DefaultGroupName=BakerChat
UninstallDisplayIcon={app}\BakerChat.exe
OutputDir=output
OutputBaseFilename=BakerChat_Setup_v1.1.4
SetupIconFile=incon.ico
Compression=lzma2
SolidCompression=yes
PrivilegesRequired=lowest
ArchitecturesInstallIn64BitMode=x64compatible
ArchitecturesAllowed=x64compatible
WizardStyle=modern

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"

[Files]
; ---------- runtime ----------
Source: "dist\BakerChat.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "dist\web\*"; DestDir: "{app}\web"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "dist\prompts\*"; DestDir: "{app}\prompts"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "README.md"; DestDir: "{app}"; Flags: ignoreversion

; ---------- source code ----------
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

; ---------- icons ----------
Source: "incon.ico"; DestDir: "{app}"; Flags: ignoreversion

[Dirs]
; Create only an empty directory: never ship the dist\config API key file.
Name: "{app}\config"

[Icons]
Name: "{group}\BakerChat"; Filename: "{app}\BakerChat.exe"; IconFilename: "{app}\incon.ico"
Name: "{group}\Source code"; Filename: "{app}\src"
Name: "{group}\Uninstall BakerChat"; Filename: "{uninstallexe}"
Name: "{autodesktop}\BakerChat"; Filename: "{app}\BakerChat.exe"; IconFilename: "{app}\incon.ico"; Tasks: desktopicon

[Run]
Filename: "{app}\BakerChat.exe"; Description: "{cm:LaunchProgram,BakerChat}"; \
    Flags: nowait postinstall skipifsilent
