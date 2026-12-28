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
; uninstall leaves them. ([Code] below does the same for the scripts an installer up to 0.6.9 put there.)
Source: "{#MySourceDir}\Scripts\*.lua"; DestDir: "{app}\Scripts"; Flags: ignoreversion onlyifdoesntexist uninsneveruninstall

[Icons]
Name: "{autoprograms}\{#MyAppName}"; Filename: "{app}\{#MyAppExeName}"
Name: "{autodesktop}\{#MyAppName}"; Filename: "{app}\{#MyAppExeName}"; Tasks: desktopicon

[Run]
Filename: "{app}\{#MyAppExeName}"; Description: "Launch {#MyAppName}"; Flags: nowait postinstall skipifsilent

[Code]
{ An installer up to 0.6.9 wrote the Lua scripts into the uninstall log. That log outlives every upgrade, and no
  flag on the [Files] entry above takes a line out of it: the uninstaller would still delete the scripts, the
  user's edits included (#3449).

  So the uninstaller keeps every script open while it works through the log, with a share mode that does not
  include deleting. Windows then refuses the delete, and the uninstaller goes on with the next entry. Nothing is
  copied or moved: a script is at its place at every moment, and an uninstall that fails, or is ended from
  outside, leaves nothing to put back, because Windows closes the files with the process. }
var
  HeldScripts: array of TFileStream;

procedure ReleaseScripts;
var
  I: Integer;
begin
  for I := 0 to GetArrayLength(HeldScripts) - 1 do
    HeldScripts[I].Free;
  SetArrayLength(HeldScripts, 0);
end;

{ Runs before the first entry of the log. Abort here ends the uninstall with exit code 1 and nothing removed. }
procedure HoldScripts;
var
  Dir: String;
  Found: TFindRec;
  Count: Integer;
  Reason: String;
begin
  Dir := ExpandConstant('{app}\Scripts\');
  if not FindFirst(Dir + '*.lua', Found) then
    Exit;
  try
    repeat
      if Found.Attributes and FILE_ATTRIBUTE_DIRECTORY = 0 then begin
        Count := GetArrayLength(HeldScripts);
        SetArrayLength(HeldScripts, Count + 1);
        try
          { fmShareDenyNone lets others read and write. It does not let them delete. }
          HeldScripts[Count] := TFileStream.Create(Dir + Found.Name, fmOpenRead or fmShareDenyNone);
        except
          Reason := GetExceptionMessage;
          SetArrayLength(HeldScripts, Count);
          Log('Cannot hold ' + Dir + Found.Name + ': ' + Reason);
          SuppressibleMsgBox('Your script cannot be opened, so it cannot be protected while {#MyAppName} is removed. ' +
            'Nothing was removed.' + #13#10#13#10 + Reason + #13#10#13#10 +
            'Close any program that uses the file, or move the file to another folder. Then uninstall again.',
            mbError, MB_OK, IDOK);
          Abort;
        end;
        Log('Keeping the user''s script: ' + Dir + Found.Name);
      end;
    until not FindNext(Found);
  finally
    FindClose(Found);
  end;
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
begin
  if CurUninstallStep = usUninstall then
    HoldScripts
  else if CurUninstallStep = usPostUninstall then
    ReleaseScripts;
end;

procedure DeinitializeUninstall;
begin
  ReleaseScripts;  { an uninstall that was stopped on the way does not reach usPostUninstall }
end;
