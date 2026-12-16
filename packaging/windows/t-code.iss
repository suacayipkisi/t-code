; The Windows installer, made from the folder packaging/windows/build.sh assembles. build.sh runs it:
;   ISCC /DAppVersion=<version> packaging/windows/t-code.iss
; It installs for the user (no administrator) or, picked in the first page, for everyone.

#ifndef AppVersion
  #define AppVersion "0.0.0"
#endif
#define Source "..\..\build\windows\t-code"

[Setup]
; the same in every version: it is how an update finds the installed t-code
AppId={{0A353DD4-40CB-4882-8D9A-76E9E3ACE853}
AppName=T-Code
AppVersion={#AppVersion}
AppVerName=T-Code {#AppVersion}
AppPublisher=suacayipkisi
AppPublisherURL=https://github.com/suacayipkisi/t-code
AppSupportURL=https://github.com/suacayipkisi/t-code/issues
AppUpdatesURL=https://github.com/suacayipkisi/t-code/releases
VersionInfoVersion={#AppVersion}
DefaultDirName={autopf}\T-Code
DefaultGroupName=T-Code
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=dialog
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0
LicenseFile=..\..\LICENSE
SetupIconFile=..\..\build\t-code.ico
UninstallDisplayIcon={app}\bin\t-code.exe
UninstallDisplayName=T-Code
OutputDir=..\..\build\windows
OutputBaseFilename=t-code-{#AppVersion}-windows-x86_64-setup
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
; PATH changed: Explorer and new consoles learn it
ChangesEnvironment=yes
ChangesAssociations=yes
CloseApplications=yes

[Languages]
Name: "en"; MessagesFile: "compiler:Default.isl"
Name: "tr"; MessagesFile: "compiler:Languages\Turkish.isl"

[CustomMessages]
en.OpenWith=Open with T-Code
tr.OpenWith=T-Code ile aç
en.Integration=Windows integration:
tr.Integration=Windows ile bütünleşme:
en.AddPath=Add t-code to PATH (start it from a terminal: t-code <folder>)
tr.AddPath=t-code'u PATH'e ekle (terminalden açmak için: t-code <klasör>)
en.FolderMenu="Open with T-Code" on folders in Explorer
tr.FolderMenu=Explorer'da klasörlere "T-Code ile aç"

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"; Flags: unchecked
Name: "path"; Description: "{cm:AddPath}"; GroupDescription: "{cm:Integration}"
Name: "foldermenu"; Description: "{cm:FolderMenu}"; GroupDescription: "{cm:Integration}"

[Files]
Source: "{#Source}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[InstallDelete]
; an older version's built-in plugins and DLLs that this one no longer has
Type: filesandordirs; Name: "{app}\share\t-code\plugins"
Type: files; Name: "{app}\bin\*.dll"

[Icons]
Name: "{autoprograms}\T-Code"; Filename: "{app}\bin\t-code.exe"; AppUserModelID: "io.github.suacayipkisi.tcode"
Name: "{autodesktop}\T-Code"; Filename: "{app}\bin\t-code.exe"; Tasks: desktopicon

[Registry]
; "Open with" lists t-code for any file
Root: HKA; Subkey: "Software\Classes\Applications\t-code.exe"; ValueType: string; ValueName: "FriendlyAppName"; ValueData: "T-Code"; Flags: uninsdeletekey
Root: HKA; Subkey: "Software\Classes\Applications\t-code.exe\DefaultIcon"; ValueType: string; ValueData: """{app}\bin\t-code.exe"",0"
Root: HKA; Subkey: "Software\Classes\Applications\t-code.exe\shell\open\command"; ValueType: string; ValueData: """{app}\bin\t-code.exe"" ""%1"""
; t-code found by name (Win+R, "start t-code") without PATH
Root: HKA; Subkey: "Software\Microsoft\Windows\CurrentVersion\App Paths\t-code.exe"; ValueType: string; ValueData: "{app}\bin\t-code.exe"; Flags: uninsdeletekey
Root: HKA; Subkey: "Software\Microsoft\Windows\CurrentVersion\App Paths\t-code.exe"; ValueType: string; ValueName: "Path"; ValueData: "{app}\bin"
; a folder, and a folder's background, open as a project
Root: HKA; Subkey: "Software\Classes\Directory\shell\t-code"; ValueType: string; ValueData: "{cm:OpenWith}"; Tasks: foldermenu; Flags: uninsdeletekey
Root: HKA; Subkey: "Software\Classes\Directory\shell\t-code"; ValueType: string; ValueName: "Icon"; ValueData: """{app}\bin\t-code.exe"",0"; Tasks: foldermenu
Root: HKA; Subkey: "Software\Classes\Directory\shell\t-code\command"; ValueType: string; ValueData: """{app}\bin\t-code.exe"" ""%V"""; Tasks: foldermenu
Root: HKA; Subkey: "Software\Classes\Directory\Background\shell\t-code"; ValueType: string; ValueData: "{cm:OpenWith}"; Tasks: foldermenu; Flags: uninsdeletekey
Root: HKA; Subkey: "Software\Classes\Directory\Background\shell\t-code"; ValueType: string; ValueName: "Icon"; ValueData: """{app}\bin\t-code.exe"",0"; Tasks: foldermenu
Root: HKA; Subkey: "Software\Classes\Directory\Background\shell\t-code\command"; ValueType: string; ValueData: """{app}\bin\t-code.exe"" ""%V"""; Tasks: foldermenu

[Run]
Filename: "{app}\bin\t-code.exe"; Description: "{cm:LaunchProgram,T-Code}"; Flags: nowait postinstall skipifsilent

[Code]
{ PATH is the user's (HKCU\Environment) for a user install, the system's for an install for everyone. }
function EnvRoot: Integer;
begin
  if IsAdminInstallMode then
    Result := HKEY_LOCAL_MACHINE
  else
    Result := HKEY_CURRENT_USER;
end;

function EnvKey: String;
begin
  if IsAdminInstallMode then
    Result := 'SYSTEM\CurrentControlSet\Control\Session Manager\Environment'
  else
    Result := 'Environment';
end;

{ Where dir is in the ';' list path: its position, 0 when it is not there (case ignored). }
function PathPos(Path, Dir: String): Integer;
begin
  Result := Pos(';' + Lowercase(Dir) + ';', ';' + Lowercase(Path) + ';');
end;

procedure AddToPath(Dir: String);
var
  Path: String;
begin
  if not RegQueryStringValue(EnvRoot, EnvKey, 'Path', Path) then
    Path := '';
  if PathPos(Path, Dir) > 0 then
    exit;
  if (Path <> '') and (Copy(Path, Length(Path), 1) <> ';') then
    Path := Path + ';';
  RegWriteExpandStringValue(EnvRoot, EnvKey, 'Path', Path + Dir);
end;

procedure RemoveFromPath(Dir: String);
var
  Path: String;
  At: Integer;
begin
  if not RegQueryStringValue(EnvRoot, EnvKey, 'Path', Path) then
    exit;
  At := PathPos(Path, Dir);
  if At = 0 then
    exit;
  { the position counts the ';' put before Path: the entry and the ';' after it go }
  Path := ';' + Path + ';';
  Delete(Path, At, Length(Dir) + 1);
  Path := Copy(Path, 2, Length(Path) - 2);
  RegWriteExpandStringValue(EnvRoot, EnvKey, 'Path', Path);
end;

procedure CurStepChanged(CurStep: TSetupStep);
begin
  if (CurStep = ssPostInstall) and WizardIsTaskSelected('path') then
    AddToPath(ExpandConstant('{app}\bin'));
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
begin
  if CurUninstallStep = usPostUninstall then
    RemoveFromPath(ExpandConstant('{app}\bin'));
end;
