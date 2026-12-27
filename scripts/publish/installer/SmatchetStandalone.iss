#define MyAppName "Smatchet"
#define MyAppExeName "Smatchet.exe"

#ifndef MyAppVersion
  #define MyAppVersion "0.0.0"
#endif

#ifndef MySourceDir
  #error "MySourceDir must point at the staged standalone payload."
#endif

#ifndef MyOutputDir
  #error "MyOutputDir must point at the release assets directory."
#endif

#ifndef MyOutputBaseFilename
  #define MyOutputBaseFilename "Smatchet-setup"
#endif

; Inno architecture identifier(s) for the staged payload. Default x64compatible
; (also runs the x64 build under Prism emulation on ARM64). The release script
; passes /DMyArchitecturesAllowed=arm64 when packaging a native ARM64 build so
; it installs to the 64-bit program-files/registry view on Windows-on-ARM.
#ifndef MyArchitecturesAllowed
  #define MyArchitecturesAllowed "x64compatible"
#endif

#ifndef MyInnoSignTool
  #define MyInnoSignTool ""
#endif

[Setup]
AppId={{6A63A3FA-86B2-4574-B0F6-7C8781B10C0F}
AppName={#MyAppName}
AppVersion={#MyAppVersion}
AppPublisher=Smatchet
DefaultDirName={localappdata}\Programs\{#MyAppName}
DefaultGroupName={#MyAppName}
DisableProgramGroupPage=yes
OutputDir={#MyOutputDir}
OutputBaseFilename={#MyOutputBaseFilename}
Compression=lzma
SolidCompression=yes
WizardStyle=modern
PrivilegesRequired=lowest
ArchitecturesAllowed={#MyArchitecturesAllowed}
ArchitecturesInstallIn64BitMode={#MyArchitecturesAllowed}
UninstallDisplayIcon={app}\{#MyAppExeName}
SetupIconFile=..\..\..\Source\Standalone\smatchet.ico
#if MyInnoSignTool != ""
SignTool={#MyInnoSignTool}
SignedUninstaller=yes
#endif

[Tasks]
Name: "desktopicon"; Description: "Create a desktop shortcut"; GroupDescription: "Additional icons:"

[Files]
Source: "{#MySourceDir}\*"; DestDir: "{app}"; Excludes: "\Scripts\*.lua"; Flags: ignoreversion recursesubdirs createallsubdirs
; The Lua console saves the user's edits into these files, so an upgrade must not replace them and an
; uninstall leaves them. (Files an installer up to 0.6.9 put there may still be in its uninstall log.)
Source: "{#MySourceDir}\Scripts\*.lua"; DestDir: "{app}\Scripts"; Flags: ignoreversion onlyifdoesntexist uninsneveruninstall

[Icons]
Name: "{autoprograms}\{#MyAppName}"; Filename: "{app}\{#MyAppExeName}"
Name: "{autodesktop}\{#MyAppName}"; Filename: "{app}\{#MyAppExeName}"; Tasks: desktopicon

[Run]
Filename: "{app}\{#MyAppExeName}"; Description: "Launch {#MyAppName}"; Flags: nowait postinstall skipifsilent
