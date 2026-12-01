; Instalador de VOCAL LIVE (Inno Setup 6). Compilar: ISCC.exe installer\vocal-live.iss
#define AppName "VOCAL LIVE"
#define AppVersion "1.1.0"
#define Src "..\build\VocalLive_artefacts\Release"

[Setup]
AppId={{6E2B6A3C-1F4D-4C1E-9C0B-6D2F5A7E8B10}
AppName={#AppName}
AppVersion={#AppVersion}
AppPublisher=mitø
AppPublisherURL=https://mitowav.com
AppSupportURL=https://github.com/mitoisgrowing/vocal-live
DefaultDirName={autopf}\{#AppName}
DefaultGroupName={#AppName}
UninstallDisplayIcon={app}\VOCAL LIVE.exe
OutputDir=..\dist
OutputBaseFilename=VOCAL-LIVE-Setup
Compression=lzma2
SolidCompression=yes
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
WizardStyle=modern
PrivilegesRequiredOverridesAllowed=dialog
LicenseFile=..\LICENSE

[Languages]
Name: "es"; MessagesFile: "compiler:Languages\Spanish.isl"
Name: "en"; MessagesFile: "compiler:Default.isl"

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"

[Files]
Source: "{#Src}\VOCAL LIVE.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#Src}\ui\*"; DestDir: "{app}\ui"; Flags: ignoreversion recursesubdirs

[Icons]
Name: "{group}\{#AppName}"; Filename: "{app}\VOCAL LIVE.exe"
Name: "{group}\Desinstalar {#AppName}"; Filename: "{uninstallexe}"
Name: "{autodesktop}\{#AppName}"; Filename: "{app}\VOCAL LIVE.exe"; Tasks: desktopicon

[Run]
Filename: "{app}\VOCAL LIVE.exe"; Description: "{cm:LaunchProgram,{#AppName}}"; Flags: nowait postinstall skipifsilent
