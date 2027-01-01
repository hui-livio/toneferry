[Setup]
AppId=ToneFerry.Windows.Preview
AppName=ToneFerry Preview
AppVersion={#Version}
AppPublisher=ToneFerry contributors
DefaultDirName={localappdata}\Programs\ToneFerry Preview
DefaultGroupName=ToneFerry Preview
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
UninstallDisplayIcon={app}\toneferry_desktop.exe
SetupIconFile={#Payload}\toneferry.ico
OutputBaseFilename={#PackageName}-Setup
Compression=lzma2
SolidCompression=yes
WizardStyle=modern
AllowNoIcons=yes
DisableProgramGroupPage=yes

ShowLanguageDialog=yes
LanguageDetectionMethod=uilanguage

[Languages]
Name: "en"; MessagesFile: "compiler:Default.isl"
Name: "zh_CN"; MessagesFile: "inno\ChineseSimplified.isl"

[CustomMessages]
en.VersionUnknown=Cannot determine the ToneFerry Preview version.
zh_CN.VersionUnknown=无法确定 ToneFerry Preview 的版本。
en.NewerInstalled=A newer ToneFerry Preview is already installed.
zh_CN.NewerInstalled=已安装更高版本的 ToneFerry Preview。
en.PreviousList=Cannot read the previous ToneFerry Preview file list.
zh_CN.PreviousList=无法读取旧版 ToneFerry Preview 的文件清单。
en.LegacyList=Cannot read the ToneFerry Preview 0.1.1 file list.
zh_CN.LegacyList=无法读取 ToneFerry Preview 0.1.1 的文件清单。
en.CurrentList=Cannot read the installed ToneFerry Preview file list.
zh_CN.CurrentList=无法读取已安装的 ToneFerry Preview 文件清单。
en.PendingList=Cannot record pending ToneFerry Preview file cleanup.
zh_CN.PendingList=无法记录下次升级时需要清理的 ToneFerry Preview 文件。

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; Flags: unchecked

[Files]
Source: "{#Payload}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs
Source: "{#Inventory}"; DestDir: "{app}"; Flags: ignoreversion
Source: "preview-0.1.1.sha256"; Flags: dontcopy

[Icons]
Name: "{group}\ToneFerry Preview"; Filename: "{app}\toneferry_desktop.exe"
Name: "{group}\ToneFerry Sample Preview"; Filename: "{app}\toneferry_sample_preview.exe"
Name: "{userdesktop}\ToneFerry Preview"; Filename: "{app}\toneferry_desktop.exe"; Tasks: desktopicon

[Run]
Filename: "{app}\toneferry_desktop.exe"; Description: "{cm:LaunchProgram,ToneFerry Preview}"; Flags: nowait postinstall skipifsilent

[Code]
const
  UninstallKey = 'Software\Microsoft\Windows\CurrentVersion\Uninstall\ToneFerry.Windows.Preview_is1';
  Inventory = '{app}\installed-files.sha256';
var
  PreviousFiles: TArrayOfString;

function FileAttributes(Path: String): LongWord;
  external 'GetFileAttributesW@kernel32.dll stdcall';

function PrepareToInstall(var NeedsRestart: Boolean): String;
var
  Installed, Incoming: Int64;
  DisplayVersion, Desktop: String;
begin
  Result := CustomMessage('VersionUnknown');
  if not StrToVersion('{#Version}', Incoming) then exit;
  Result := CustomMessage('NewerInstalled');
  if RegQueryStringValue(HKCU64, UninstallKey, 'DisplayVersion', DisplayVersion) then
    if not StrToVersion(DisplayVersion, Installed) or
       (ComparePackedVersion(Installed, Incoming) > 0) then exit;
  Desktop := ExpandConstant('{app}\toneferry_desktop.exe');
  if GetPackedVersion(Desktop, Installed) then
    if ComparePackedVersion(Installed, Incoming) > 0 then exit;
  SetArrayLength(PreviousFiles, 0);
  if FileExists(ExpandConstant(Inventory)) then begin
    if not LoadStringsFromFile(ExpandConstant(Inventory), PreviousFiles) then begin
      Result := CustomMessage('PreviousList');
      exit;
    end;
  end else if (DisplayVersion = '0.1.1') and FileExists(Desktop) then begin
    { The first preview did not install a manifest. Only match its exact file hashes. }
    ExtractTemporaryFile('preview-0.1.1.sha256');
    if not LoadStringsFromFile(ExpandConstant('{tmp}\preview-0.1.1.sha256'), PreviousFiles) then begin
      Result := CustomMessage('LegacyList');
      exit;
    end;
  end;
  Result := '';
end;

{ Never follow reparse points or accept paths outside the selected install folder. }
function IsLocalFile(Name: String): Boolean;
var
  Path, Part: String;
  Separator: Integer;
begin
  Result := False;
  if (Pos(':', Name) <> 0) or (Pos('/', Name) <> 0) then exit;
  Path := ExpandConstant('{app}');
  repeat
    Separator := Pos('\', Name);
    if Separator = 0 then Part := Name
    else begin
      Part := Copy(Name, 1, Separator - 1);
      Delete(Name, 1, Separator);
    end;
    if (Part = '') or (Trim(Part) <> Part) then exit;
    if Part[Length(Part)] = '.' then exit;
    Path := Path + '\' + Part;
    if (FileAttributes(Path) and $400) <> 0 then exit;
  until Separator = 0;
  Result := FileExists(Path);
end;

{ Keep the original hash for a later retry. A modified file is no longer ours to delete. }
function NeedsRetry(Path, ExpectedHash: String): Boolean;
begin
  Result := True;
  try
    if CompareText(GetSHA256OfFile(Path), ExpectedHash) <> 0 then
      Result := False
    else
      Result := not DeleteFile(Path);
  except
    Log('Could not check obsolete file: ' + GetExceptionMessage);
  end;
end;

procedure CurStepChanged(CurStep: TSetupStep);
var
  CurrentFiles, Pending: TArrayOfString;
  I, J, Count: Integer;
  Name, Path: String;
  Retained: Boolean;
begin
  if CurStep <> ssPostInstall then exit;
  if not LoadStringsFromFile(ExpandConstant(Inventory), CurrentFiles) then
    RaiseException(CustomMessage('CurrentList'));
  Count := 0;
  SetArrayLength(Pending, GetArrayLength(PreviousFiles));
  for I := 0 to GetArrayLength(PreviousFiles) - 1 do begin
    Name := Copy(PreviousFiles[I], 67, MaxInt);
    Retained := False;
    for J := 0 to GetArrayLength(CurrentFiles) - 1 do
      if CompareText(Name, Copy(CurrentFiles[J], 67, MaxInt)) = 0 then begin
        Retained := True;
        break;
      end;
    if not Retained and IsLocalFile(Name) then begin
      Path := ExpandConstant('{app}\') + Name;
      if NeedsRetry(Path, Copy(PreviousFiles[I], 1, 64)) then begin
        Log('Will retry removing obsolete file on next upgrade: ' + Path);
        Pending[Count] := PreviousFiles[I];
        Count := Count + 1;
      end;
    end;
  end;
  if Count > 0 then begin
    SetArrayLength(Pending, Count);
    if not SaveStringsToUTF8File(ExpandConstant(Inventory), Pending, True) then
      RaiseException(CustomMessage('PendingList'));
  end;
end;
