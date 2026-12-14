; WingControl - Inno Setup 6.6+ (per-user, dark/light wizard following Windows).
; Payload comes from build\stage, filled by scripts\package.ps1.
#define AppVer "0.1.0"

[Setup]
AppId={{8C2F5B1E-4A7D-4E39-9B61-3F0D2C7A9E15}
AppName=WingControl
AppVersion={#AppVer}
AppVerName=WingControl {#AppVer}
AppPublisher=WingControl
VersionInfoVersion={#AppVer}
DefaultDirName={autopf}\WingControl
DefaultGroupName=WingControl
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0.17763
WizardStyle=modern dynamic
WizardSizePercent=110
OutputDir=..\dist
OutputBaseFilename=WingControl-Setup
Compression=lzma2/ultra64
SolidCompression=yes
UninstallDisplayName=WingControl
UninstallDisplayIcon={app}\WingControl.exe
CloseApplications=yes
RestartApplications=no
CreateUninstallRegKey=not IsTestMode
SetupLogging=yes

[Languages]
Name: "ptbr"; MessagesFile: "compiler:Languages\BrazilianPortuguese.isl"

[Messages]
ptbr.WelcomeLabel2=Perfis de monitor HDR, SDR e Competitivo com um clique.%n%nInstalação apenas para este usuário, sem privilégios de administrador. Seus perfis existentes serão preservados.

[Tasks]
Name: "desktopicon"; Description: "Criar atalho na área de trabalho"; Flags: unchecked; Check: not IsTestMode
Name: "startup"; Description: "Iniciar com o Windows (na bandeja)"; Flags: unchecked; Check: not IsTestMode

[Files]
Source: "..\build\stage\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[Icons]
Name: "{autoprograms}\WingControl"; Filename: "{app}\WingControl.exe"; Check: not IsTestMode
Name: "{autodesktop}\WingControl"; Filename: "{app}\WingControl.exe"; Tasks: desktopicon
Name: "{userstartup}\WingControl"; Filename: "{app}\WingControl.exe"; Parameters: "--tray"; Tasks: startup

[Run]
Filename: "{app}\WingControl.exe"; Description: "Abrir o WingControl"; Flags: nowait postinstall skipifsilent

[Code]
// /TEST=1: QA install with no shortcuts and no uninstall registry entry.
function IsTestMode: Boolean;
begin
  Result := ExpandConstant('{param:TEST|0}') = '1';
end;
