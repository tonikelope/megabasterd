[Setup]
AppId={{E6D8A24E-B5BF-48C4-945C-7F735BA57279}
AppName=MegaBasterd2
AppVersion={#ReleaseVersion}
VersionInfoVersion={#ReleaseVersion}.0
AppPublisher=tonikelope Solutions S.L.
AppPublisherURL=https://github.com/tonikelope/megabasterd
DefaultDirName={localappdata}\Programs\MegaBasterd2
DefaultGroupName=MegaBasterd2
DisableProgramGroupPage=yes
DisableDirPage=yes
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
UninstallDisplayIcon={app}\bin\megabasterd2.exe
SetupIconFile=..\..\src\ui\assets\app-spade.ico
OutputDir={#Output}
OutputBaseFilename=MegaBasterd2-{#ReleaseVersion}-Windows-x64-Setup
Compression=lzma2/fast
SolidCompression=yes
WizardStyle=modern dynamic windows11 hidebevels
DisableWelcomePage=no
WizardImageFile=..\..\src\ui\assets\app-spade.png
WizardSmallImageFile=..\..\src\ui\assets\app-spade.png
WizardSizePercent=110
ShowLanguageDialog=no
UsePreviousLanguage=yes
CloseApplications=no
RestartApplications=no
AppMutex=Local\MegaBasterd2-Installed-Running

[Languages]
Name: "en"; MessagesFile: "compiler:Default.isl"
Name: "es"; MessagesFile: "compiler:Languages\Spanish.isl"

[Messages]
es.WelcomeLabel1=Te damos la bienvenida a MegaBasterd2
es.WelcomeLabel2=Descargas, subidas y gestión de tus cuentas de MEGA en un solo lugar.%n%nSe instalará la versión {#ReleaseVersion} solo para tu usuario. Se conservarán tus cuentas, tus ajustes y el historial de transferencias.
en.WelcomeLabel1=Welcome to MegaBasterd2
en.WelcomeLabel2=Downloads, uploads and your MEGA accounts in one place.%n%nVersion {#ReleaseVersion} will be installed for your user account. Your accounts, settings and transfer history will be preserved.

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"

[Files]
Source: "{#Stage}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "..\..\LICENSE"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
Name: "{autoprograms}\MegaBasterd2"; Filename: "{app}\bin\megabasterd2.exe"; WorkingDir: "{app}\bin"
Name: "{autodesktop}\MegaBasterd2"; Filename: "{app}\bin\megabasterd2.exe"; WorkingDir: "{app}\bin"; Tasks: desktopicon

[Run]
Filename: "{app}\bin\megabasterd2.exe"; Description: "{cm:LaunchProgram,MegaBasterd2}"; Flags: postinstall nowait skipifsilent
Filename: "{app}\bin\megabasterd2.exe"; Flags: nowait; Check: IsAppUpdate

[Code]
procedure CenterSpade(Image: TBitmapImage);
var
  Side: Integer;
begin
  Side := Image.Width - ScaleX(44);
  Image.Left := Image.Left + ScaleX(22);
  Image.Top := Image.Top + (Image.Height - Side) div 2;
  Image.Width := Side;
  Image.Height := Side;
end;

procedure InitializeWizard;
begin
  CenterSpade(WizardForm.WizardBitmapImage);
  CenterSpade(WizardForm.WizardBitmapImage2);
end;

function IsAppUpdate: Boolean;
begin
  Result := WizardSilent and (ExpandConstant('{param:MB2UPDATE|0}') = '1');
end;
