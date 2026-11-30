; connectyourpro — Inno Setup installer script
; Bundles the app + ViGEmBus driver (installed only when missing).
; Build:  ISCC.exe connectyourpro.iss   (run from this directory)
; Expects ..\build\testapp.exe to exist (build via ..\build_release.bat)
; and redist\ViGEmBus_Setup.exe (ViGEmBus 1.22.0 from nefarius/ViGEmBus releases).

#define MyAppName "connectyourpro"
#define MyAppVersion "1.2.0"
#define MyAppPublisher "connectyourpro"
#define MyAppURL "https://connectyour.pro"
#define MyAppExeName "connectyourpro.exe"

[Setup]
AppId={{8E1C7A52-6B0F-4E1B-9A57-3D92F4B7A1C6}
AppName={#MyAppName}
AppVersion={#MyAppVersion}
AppPublisher={#MyAppPublisher}
AppPublisherURL={#MyAppURL}
AppSupportURL={#MyAppURL}
DefaultDirName={autopf}\{#MyAppName}
DefaultGroupName={#MyAppName}
DisableProgramGroupPage=yes
LicenseFile=..\LICENSE
OutputDir=Output
OutputBaseFilename=connectyourpro-setup-{#MyAppVersion}
Compression=lzma2
SolidCompression=yes
WizardStyle=modern
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
PrivilegesRequired=admin
UninstallDisplayName={#MyAppName}
SetupIconFile=..\testapp\assets\connectyourpro.ico
UninstallDisplayIcon={app}\{#MyAppExeName},0

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"
Name: "polish"; MessagesFile: "compiler:Languages\Polish.isl"

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"; Flags: unchecked
Name: "gamecompat"; Description: "{cm:GameCompatibility}"; Flags: unchecked; Check: IsAmd64Windows

[CustomMessages]
english.GameCompatibility=Hide connected Nintendo controllers from games with HidHide (optional driver)
polish.GameCompatibility=Ukryj podłączone kontrolery Nintendo przed grami przez HidHide (opcjonalny sterownik)

[Files]
Source: "..\build\testapp.exe"; DestDir: "{app}"; DestName: "{#MyAppExeName}"; Flags: ignoreversion
Source: "..\LICENSE"; DestDir: "{app}"; Flags: ignoreversion
Source: "redist\ViGEmBus_Setup.exe"; DestDir: "{tmp}"; Flags: deleteafterinstall
Source: "redist\HidHide_1.5.230_x64.exe"; Flags: dontcopy
Source: "HidHide-LICENSE.txt"; DestDir: "{app}\licenses"; Flags: ignoreversion
Source: "game-compatibility.ps1"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
Name: "{group}\{#MyAppName}"; Filename: "{app}\{#MyAppExeName}"
Name: "{autodesktop}\{#MyAppName}"; Filename: "{app}\{#MyAppExeName}"; IconFilename: "{app}\{#MyAppExeName}"; IconIndex: -101; Tasks: desktopicon
Name: "{group}\Configure game compatibility"; Filename: "{sys}\WindowsPowerShell\v1.0\powershell.exe"; Parameters: "-NoProfile -ExecutionPolicy Bypass -File ""{app}\game-compatibility.ps1"" -Interactive"; IconFilename: "{app}\{#MyAppExeName}"; Flags: runminimized; Tasks: gamecompat
Name: "{group}\Restore Nintendo controllers"; Filename: "{sys}\WindowsPowerShell\v1.0\powershell.exe"; Parameters: "-NoProfile -ExecutionPolicy Bypass -File ""{app}\game-compatibility.ps1"" -Mode Restore -Interactive"; IconFilename: "{app}\{#MyAppExeName}"; Flags: runminimized; Tasks: gamecompat

[Run]
; Install the ViGEmBus driver only when it is not present yet
Filename: "{tmp}\ViGEmBus_Setup.exe"; Parameters: "/passive /norestart"; \
    StatusMsg: "Installing ViGEmBus driver (virtual gamepad)..."; \
    Check: not ViGEmBusInstalled; Flags: waituntilterminated
Filename: "{app}\{#MyAppExeName}"; Description: "{cm:LaunchProgram,{#MyAppName}}"; \
    Flags: nowait postinstall skipifsilent

[UninstallRun]
Filename: "{sys}\WindowsPowerShell\v1.0\powershell.exe"; Parameters: "-NoProfile -ExecutionPolicy Bypass -File ""{app}\game-compatibility.ps1"" -Mode Restore"; Flags: runhidden waituntilterminated skipifdoesntexist; Check: HasManagedRules; RunOnceId: "restoreHidHide"

[Code]
var
  HidHideNeedsRestart: Boolean;

function IsAmd64Windows: Boolean;
begin
  Result := ProcessorArchitecture = paX64;
end;

function HasManagedRules: Boolean;
begin
  Result := RegKeyExists(HKLM64, 'SOFTWARE\connectyourpro\HidHide');
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
var
  PackagePath: String;
  ExitCode: Integer;
begin
  Result := '';
  if not WizardIsTaskSelected('gamecompat') or RegKeyExists(HKLM, 'SYSTEM\CurrentControlSet\Services\HidHide') then Exit;
  ExtractTemporaryFile('HidHide_1.5.230_x64.exe');
  PackagePath := ExpandConstant('{tmp}\HidHide_1.5.230_x64.exe');
  if CompareText(GetSHA256OfFile(PackagePath), 'F4BBBCB82E6258641B887C74BC81C4C5F66E4AA811808DFC304347687B7605F6') <> 0 then begin
    Result := 'HidHide installer checksum mismatch.';
    Exit;
  end;
  if not Exec(PackagePath, '/exenoui /quiet /norestart REBOOT=ReallySuppress', '', SW_HIDE, ewWaitUntilTerminated, ExitCode)
     or ((ExitCode <> 0) and (ExitCode <> 3010)) then
    Result := Format('HidHide setup failed (%d).', [ExitCode]);
  HidHideNeedsRestart := ExitCode = 3010;
end;

function NeedRestart: Boolean;
begin
  Result := HidHideNeedsRestart;
end;

procedure CurStepChanged(CurStep: TSetupStep);
var
  Mode: String;
  ExitCode: Integer;
begin
  if CurStep <> ssPostInstall then Exit;
  if WizardIsTaskSelected('gamecompat') then Mode := 'Enable'
  else if HasManagedRules then Mode := 'Restore'
  else Exit;
  if not Exec(ExpandConstant('{sys}\WindowsPowerShell\v1.0\powershell.exe'),
      ExpandConstant('-NoProfile -ExecutionPolicy Bypass -File "{app}\game-compatibility.ps1" -Mode ') + Mode,
      '', SW_HIDE, ewWaitUntilTerminated, ExitCode) or (ExitCode <> 0) then begin
    Log(Format('Game compatibility configuration failed (%d).', [ExitCode]));
    SuppressibleMsgBox('HidHide settings need attention. After restarting Windows, use Configure game compatibility in the Start menu.', mbInformation, MB_OK, IDOK);
  end;
end;

function ViGEmBusInstalled: Boolean;
begin
  // The ViGEmBus kernel service registers here once the driver is installed
  Result := RegKeyExists(HKLM, 'SYSTEM\CurrentControlSet\Services\ViGEmBus');
end;
