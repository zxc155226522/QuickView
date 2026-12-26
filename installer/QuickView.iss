; QuickView-Z Inno Setup Script
; Version: 1.1.0
; Modified from QuickView by justnullname

#define MyAppName "QuickView-Z"
#ifndef ExePath
  #define ExePath "..\Release\" + AppArch + "\QuickView-Z.exe"
#endif

#ifndef MyAppVersion
  #if FileExists(ExePath)
    #define MyAppVersion GetFileVersion(ExePath)
  #else
    #define MyAppVersion "2.1.0"
  #endif
#endif
#define MyAppPublisher "QuickView-Z"
#define MyAppURL "https://github.com/zxc155226522/QuickView"
#define MyAppExeName "QuickView-Z.exe"

; Architectures: x64, arm64
#ifndef AppArch
  #define AppArch "x64"
#endif

[Setup]
AppId={{D175135F-5C7A-4E7B-B41E-C638E75C421A}
AppName={#MyAppName}
AppVersion={#MyAppVersion}
AppPublisher={#MyAppPublisher}
AppPublisherURL={#MyAppURL}
AppSupportURL={#MyAppURL}
AppUpdatesURL={#MyAppURL}
DefaultDirName={autopf}\{#MyAppName}
DefaultGroupName={#MyAppName}
AllowNoIcons=yes
LicenseFile=..\LICENSE
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=dialog
OutputDir=..\Release\installer
#ifdef OutputName
  OutputBaseFilename={#OutputName}
#else
  OutputBaseFilename=QuickView-Z_Installer_{#AppArch}
#endif
SetupIconFile=..\QuickView.ico
UninstallDisplayIcon={app}\{#MyAppExeName}
Compression=lzma
SolidCompression=yes
WizardStyle=modern

#if AppArch == "x64"
  ArchitecturesAllowed=x64
  ArchitecturesInstallIn64BitMode=x64
#elif AppArch == "arm64"
  ArchitecturesAllowed=arm64
  ArchitecturesInstallIn64BitMode=arm64
#endif

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"; Flags: checkedonce

[Files]
; Assume build artifacts are organized in Release\<Arch>\ directory
Source: "{#ExePath}"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\LICENSE"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
Name: "{group}\{#MyAppName}"; Filename: "{app}\{#MyAppExeName}"
Name: "{group}\{cm:UninstallProgram,{#MyAppName}}"; Filename: "{uninstallexe}"
Name: "{autodesktop}\{#MyAppName}"; Filename: "{app}\{#MyAppExeName}"; Tasks: desktopicon

[Run]
Filename: "{app}\{#MyAppExeName}"; Description: "{cm:LaunchProgram,{#StringChange(MyAppName, '&', '&&')}}"; Flags: nowait postinstall skipifsilent

[UninstallRun]
Filename: "{app}\{#MyAppExeName}"; Parameters: "--uninstall"; Flags: runhidden

[UninstallDelete]
Type: files; Name: "{app}\QuickView.ini"
Type: files; Name: "{app}\*.old"
Type: filesandordirs; Name: "{userappdata}\QuickView"

[Code]
procedure InitializeWizard;
var
  ExistingPath: String;
  UpgradeMsg: String;
begin
  // Check if QuickView is already installed
  // The AppId is {D175135F-5C7A-4E7B-B41E-C638E75C421A}
  if RegQueryStringValue(HKLM, 'SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\{D175135F-5C7A-4E7B-B41E-C638E75C421A}_is1', 'InstallLocation', ExistingPath) or
     RegQueryStringValue(HKCU, 'SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\{D175135F-5C7A-4E7B-B41E-C638E75C421A}_is1', 'InstallLocation', ExistingPath) then
  begin
    UpgradeMsg := 'QuickView has detected an existing installation on your system.' + #13#10#13#10 +
                  'The installer will now update your current version to the latest one while preserving your settings.' + #13#10#13#10 +
                  'Click Next to continue with the update.';
    WizardForm.WelcomeLabel2.Caption := UpgradeMsg;
  end;
end;
