#ifndef AppVersion
  #define AppVersion "1.0.0"
#endif
#ifndef SourceRoot
  #define SourceRoot "..\.."
#endif
#ifndef BinDir
  #define BinDir "..\..\build\bin\Release"
#endif

[Setup]
AppId={{8E7B42A1-4D2C-4E1A-9B88-3F7E290A6464}
AppName=Vortex64
AppVersion={#AppVersion}
AppPublisher=PlasmaXY11533
AppPublisherURL=https://github.com/PlasmaXY11533/Vortex64
AppSupportURL=https://github.com/PlasmaXY11533/Vortex64/issues
DefaultDirName={autopf}\Vortex64
DefaultGroupName=Vortex64
AllowNoIcons=yes
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
Compression=lzma2/ultra64
SolidCompression=yes
WizardStyle=modern
OutputDir={#SourceRoot}
OutputBaseFilename=Vortex64-Setup
PrivilegesRequired=admin

[Languages]
Name: "russian"; MessagesFile: "compiler:Languages\Russian.isl"
Name: "english"; MessagesFile: "compiler:Default.isl"

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"

[Files]
Source: "{#BinDir}\vortex64.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#BinDir}\vortex64-cli.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#SourceRoot}\packaging\windows\hwaccess.sys"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#SourceRoot}\scripts\setup_dev_driver.ps1"; DestDir: "{app}\scripts"; Flags: ignoreversion
Source: "{#SourceRoot}\README.md"; DestDir: "{app}"; Flags: ignoreversion isreadme

[Icons]
Name: "{group}\Vortex64"; Filename: "{app}\vortex64.exe"
Name: "{group}\{cm:UninstallProgram,Vortex64}"; Filename: "{uninstallexe}"
Name: "{autodesktop}\Vortex64"; Filename: "{app}\vortex64.exe"; Tasks: desktopicon

[Run]
Filename: "{app}\vortex64.exe"; Description: "{cm:LaunchProgram,Vortex64}"; Flags: nowait postinstall skipifsilent
