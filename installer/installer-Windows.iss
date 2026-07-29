; ROI Editor Plus installer
; Adapted from the original obs-roi-ui installer template by Dennis Sädtler.
; Build: stage the plugin files into ..\release\Package (obs-plugins\64bit +
; data\obs-plugins\obs-roi-ui), then compile this script with Inno Setup 6.

#define MyAppName "ROI Editor Plus"
#define MyAppModule "obs-roi-ui"
#define MyAppVersion "1.3.0"
#define MyAppPublisher "omegatron (fork of Dennis Sädtler's obs-roi-ui)"
#define MyAppURL "https://github.com/omegatron/obs-roi-ui"

[Setup]
; NOTE: The value of AppId uniquely identifies this application.
; Same UUID as the original plugin so upgrades replace it cleanly.
AppId={{20fbf496-43e5-4d30-a2df-8306b3dd665d}
AppName={#MyAppName}
AppVersion={#MyAppVersion}
AppPublisher={#MyAppPublisher}
AppPublisherURL={#MyAppURL}
AppSupportURL={#MyAppURL}/issues
AppUpdatesURL={#MyAppURL}/releases
DefaultDirName={code:GetDirName}
DefaultGroupName={#MyAppName}
OutputBaseFilename={#MyAppModule}-{#MyAppVersion}-windows-x64-Installer
OutputDir=..\release
Compression=lzma
SolidCompression=yes
DirExistsWarning=no

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Files]
Source: "..\release\Package\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "..\LICENSE"; Flags: dontcopy
; NOTE: Don't use "Flags: ignoreversion" on any shared system files

[Icons]
Name: "{group}\{cm:ProgramOnTheWeb,{#MyAppName}}"; Filename: "{#MyAppURL}"
Name: "{group}\{cm:UninstallProgram,{#MyAppName}}"; Filename: "{uninstallexe}"

[Code]
const
  TermsEnd = 'END OF TERMS AND CONDITIONS';

procedure InitializeWizard();
var
  GPLText: AnsiString;
  LicenseText: String;
  CutOff: Integer;
  Page: TOutputMsgMemoWizardPage;
begin
  ExtractTemporaryFile('LICENSE');
  LoadStringFromFile(ExpandConstant('{tmp}\LICENSE'), GPLText);
  LicenseText := String(GPLText);

  // The GPL text ends with an appendix explaining how to apply the licence
  // to your own programs, complete with unfilled placeholders. That is
  // boilerplate for authors, not terms the user is agreeing to, so stop at
  // the end of the terms themselves.
  CutOff := Pos(TermsEnd, LicenseText);
  if CutOff > 0 then
    LicenseText := Copy(LicenseText, 1, CutOff + Length(TermsEnd) - 1);

  Page := CreateOutputMsgMemoPage(wpWelcome,
    'License Information', 'Please review the license terms before installing {#MyAppName}',
    'Press Page Down to see the rest of the agreement. Once you are aware of your rights, click Next to continue.',
    LicenseText
  );
end;

// credit where it's due :
// following function come from https://github.com/Xaymar/obs-studio_amf-encoder-plugin/blob/master/%23Resources/Installer.in.iss#L45
function GetDirName(Value: string): string;
var
  InstallPath: string;
begin
  // initialize default path, which will be returned when the following registry
  // key queries fail due to missing keys or for some different reason
  Result := '{autopf}\obs-studio';
  // query the first registry value; if this succeeds, return the obtained value
  if RegQueryStringValue(HKLM32, 'SOFTWARE\OBS Studio', '', InstallPath) then
    Result := InstallPath
end;
