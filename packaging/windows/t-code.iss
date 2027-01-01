; The Windows installer, made from the folder packaging/windows/build.sh assembles. build.sh runs it:
;   ISCC /DAppVersion=<version> /DAppNumbers=<its numbers alone> packaging/windows/t-code.iss
; It installs for the user (no administrator) or, picked in the first page, for everyone.

#ifndef AppVersion
  #define AppVersion "0.0.0"
#endif
#ifndef AppNumbers
  #define AppNumbers "0.0.0"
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
; numbers only: Windows takes no others
VersionInfoVersion={#AppNumbers}
VersionInfoTextVersion={#AppVersion}
VersionInfoProductTextVersion={#AppVersion}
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
en.ViewReadme=Show README.txt (what else to install, the source code)
tr.ViewReadme=README.txt'yi göster (başka neler kurulmalı, kaynak kodu)
en.DeleteData=Also delete T-Code's settings, session, log, user plugins and cache?%n%n%1%n%nChoose No to keep them for a later install.
tr.DeleteData=T-Code'un ayarları, oturumu, günlüğü, kullanıcı eklentileri ve önbelleği de silinsin mi?%n%n%1%n%nSonraki bir kurulumda kullanmak için saklamak isterseniz Hayır deyin.
en.NotEmpty=%1 already holds other files.%n%nUninstalling deletes T-Code's folder with all it holds, so it goes into an empty folder or one T-Code is in. Pick another, or add \T-Code to it.
tr.NotEmpty=%1 klasöründe başka dosyalar var.%n%nKaldırma T-Code'un klasörünü içindekilerle birlikte siler; bu yüzden boş bir klasöre ya da T-Code'un olduğu bir klasöre kurulur. Başka bir klasör seçin ya da sonuna \T-Code ekleyin.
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

[UninstallDelete]
; what t-code put in its own folder after installing (an older version's files, built plugins)
Type: filesandordirs; Name: "{app}"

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
; waituntilidle: until its start-up screen is there. Setup, the window in front, closes only then: closed
; sooner, Windows put Explorer in front and t-code behind it
Filename: "{app}\bin\t-code.exe"; Description: "{cm:LaunchProgram,T-Code}"; Flags: waituntilidle postinstall skipifsilent
; t-code's own update (src/update/update.c) runs this silently once t-code closed: it starts again
Filename: "{app}\bin\t-code.exe"; Flags: nowait postinstall skipifnotsilent runasoriginaluser; Check: RestartAsked
Filename: "{app}\README.txt"; Description: "{cm:ViewReadme}"; Flags: postinstall shellexec skipifsilent unchecked

[Code]
{ /TCODE_RESTART=1: t-code's update started this installer and closed for it. }
function RestartAsked: Boolean;
begin
  Result := ExpandConstant('{param:TCODE_RESTART|0}') = '1';
end;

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

{ Whether folder has anything in it. }
function HasFiles(Folder: String): Boolean;
var
  Found: TFindRec;
begin
  Result := False;
  if FindFirst(Folder + '\*', Found) then
    try
      repeat
        if (Found.Name <> '.') and (Found.Name <> '..') then begin
          Result := True;
          exit;
        end;
      until not FindNext(Found);
    finally
      FindClose(Found);
    end;
end;

{ The folder picked: empty, new, or T-Code's (an update), since uninstalling deletes all of it. }
function NextButtonClick(CurPageID: Integer): Boolean;
var
  Dir: String;
begin
  Result := True;
  if CurPageID = wpSelectDir then begin
    Dir := WizardDirValue;
    if DirExists(Dir) and HasFiles(Dir) and not FileExists(Dir + '\bin\t-code.exe') then begin
      MsgBox(FmtMessage(CustomMessage('NotEmpty'), [Dir]), mbError, MB_OK);
      Result := False;
    end;
  end;
end;

procedure CurStepChanged(CurStep: TSetupStep);
begin
  if (CurStep = ssPostInstall) and WizardIsTaskSelected('path') then
    AddToPath(ExpandConstant('{app}\bin'));
end;

{ The files of folder whose names match pattern go (folders with what they hold). }
procedure DeleteMatching(Folder, Pattern: String);
var
  Found: TFindRec;
begin
  if FindFirst(Folder + '\' + Pattern, Found) then
    try
      repeat
        if (Found.Name <> '.') and (Found.Name <> '..') then begin
          { DelTree takes a folder only: for a file it did nothing }
          if (Found.Attributes and FILE_ATTRIBUTE_DIRECTORY) <> 0 then
            DelTree(Folder + '\' + Found.Name, True, True, True)
          else
            DeleteFile(Folder + '\' + Found.Name);
        end;
      until not FindNext(Found);
    finally
      FindClose(Found);
    end;
end;

{ The user's T-Code data, which installing does not put there and so uninstalling keeps unless
  asked: settings, session, log, plugins installed by the user (%LOCALAPPDATA%\t-code), the cache
  (%LOCALAPPDATA%\cache\t-code, the plugins built there as t-code-<plugin>, GTK's own there), and
  what a running t-code leaves in %TEMP%. README.txt lists the same. }
procedure DeleteUserData;
var
  Local, Cache: String;
begin
  Local := ExpandConstant('{localappdata}');
  Cache := Local + '\cache';
  DelTree(Local + '\t-code', True, True, True);
  DelTree(Cache + '\t-code', True, True, True);
  DeleteMatching(Cache, 't-code-*');
  DelTree(Cache + '\gtk-4.0', True, True, True);
  RemoveDir(Cache); { only when nothing else is in it: t-code made it, others may use it too }
  DeleteMatching(GetEnv('TEMP'), 't-code-*');
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
var
  Where: String;
begin
  if CurUninstallStep = usPostUninstall then begin
    RemoveFromPath(ExpandConstant('{app}\bin'));
    Where := ExpandConstant('{localappdata}\t-code') + #13#10 + ExpandConstant('{localappdata}\cache\t-code');
    if not UninstallSilent and
       (MsgBox(FmtMessage(CustomMessage('DeleteData'), [Where]), mbConfirmation, MB_YESNO or MB_DEFBUTTON2) = IDYES) then
      DeleteUserData;
  end;
end;
