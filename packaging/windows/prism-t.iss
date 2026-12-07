; Prism-T Windows Installer Script (Inno Setup 7)

#ifndef MyAppVersion
  #define MyAppVersion "0.1.0"
#endif

#ifndef StageDir
  #define StageDir "..\..\dist\stage"
#endif

#ifndef OutputDirPath
  #define OutputDirPath "..\..\dist"
#endif

#define MyAppName "Prism-T"
#define MyAppPublisher "Prism-T Project"
#define MyAppURL "https://github.com/senran-N/prism-t"
#define MyAppUpdatesURL "https://github.com/senran-N/prism-t/releases"
#define MyAppSupportURL "https://github.com/senran-N/prism-t/issues"
#define MyAppExeName "Prism-T.exe"

[Setup]
AppId={{A7C4F8D2-91E6-4B3A-8C1F-5E0D9A3B7C2E}
AppName={#MyAppName}
AppVersion={#MyAppVersion}
AppVerName={#MyAppName} {#MyAppVersion}
AppPublisher={#MyAppPublisher}
AppPublisherURL={#MyAppURL}
AppSupportURL={#MyAppSupportURL}
AppUpdatesURL={#MyAppUpdatesURL}
DefaultDirName={autopf}\{#MyAppName}
DefaultGroupName={#MyAppName}
AllowNoIcons=yes
LicenseFile=..\..\LICENSE
OutputDir={#OutputDirPath}
OutputBaseFilename=Prism-T-{#MyAppVersion}-Setup
SetupIconFile=..\..\assets\prism-t.ico
UninstallDisplayIcon={app}\{#MyAppExeName}
UninstallDisplayName={#MyAppName} {#MyAppVersion}
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=dialog
CloseApplications=yes
RestartApplications=no
ChangesAssociations=no
VersionInfoVersion={#MyAppVersion}.0
VersionInfoProductName={#MyAppName}
VersionInfoProductVersion={#MyAppVersion}
VersionInfoDescription=Prism-T Manga Localization Studio Installer
VersionInfoCopyright=Copyright (C) 2026 Prism-T Contributors (GPL-3.0)

[Languages]
Name: "chinesesimplified"; MessagesFile: "compiler:Languages\ChineseSimplified.isl"
Name: "english"; MessagesFile: "compiler:Default.isl"

[CustomMessages]
chinesesimplified.LaunchAfterInstall=启动 Prism-T
english.LaunchAfterInstall=Launch Prism-T
chinesesimplified.RemoveUserDataPrompt=是否同时删除用户数据目录（作品库、设置与已下载的视觉模型）？%n%n路径：%1
english.RemoveUserDataPrompt=Do you also want to delete Prism-T user data (works database, settings, and downloaded visual models)?%n%nPath: %1

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"

[Files]
Source: "{#StageDir}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[Icons]
Name: "{group}\{#MyAppName}"; Filename: "{app}\{#MyAppExeName}"; IconFilename: "{app}\{#MyAppExeName}"
Name: "{group}\{cm:UninstallProgram,{#MyAppName}}"; Filename: "{uninstallexe}"
Name: "{autodesktop}\{#MyAppName}"; Filename: "{app}\{#MyAppExeName}"; IconFilename: "{app}\{#MyAppExeName}"; Tasks: desktopicon

[Run]
Filename: "{app}\{#MyAppExeName}"; Description: "{cm:LaunchAfterInstall}"; Flags: nowait postinstall skipifsilent

[Code]
procedure StopBackgroundDaemon();
var
  ResultCode: Integer;
begin
  Exec(ExpandConstant('{sys}\taskkill.exe'), '/IM prismtd.exe /T /F', '', SW_HIDE, ewWaitUntilTerminated, ResultCode);
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
begin
  StopBackgroundDaemon();
  Result := '';
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
var
  DataDir: String;
begin
  if CurUninstallStep = usUninstall then
  begin
    StopBackgroundDaemon();
  end
  else if CurUninstallStep = usPostUninstall then
  begin
    if not UninstallSilent then
    begin
      DataDir := ExpandConstant('{localappdata}\Prism-T');
      if DirExists(DataDir) then
      begin
        if MsgBox(FmtMessage(CustomMessage('RemoveUserDataPrompt'), [DataDir]), mbConfirmation, MB_YESNO or MB_DEFBUTTON2) = IDYES then
        begin
          DelTree(DataDir, True, True, True);
        end;
      end;
    end;
  end;
end;
