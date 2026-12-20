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
ShowLanguageDialog=yes
LanguageDetectionMethod=uilanguage
UsePreviousLanguage=no
CloseApplications=no
RestartApplications=no
AppMutex=Local\MegaBasterd2-Installed-Running

[Languages]
Name: "en"; MessagesFile: "compiler:Default.isl"
Name: "es"; MessagesFile: "compiler:Languages\Spanish.isl"

#if FileExists(CompilerPath + "Languages\Arabic.isl")
Name: "ar"; MessagesFile: "compiler:Languages\Arabic.isl"
#endif
#if FileExists(CompilerPath + "Languages\Armenian.isl")
Name: "hy"; MessagesFile: "compiler:Languages\Armenian.isl"
#endif
#if FileExists(CompilerPath + "Languages\BrazilianPortuguese.isl")
Name: "ptBR"; MessagesFile: "compiler:Languages\BrazilianPortuguese.isl"
#endif
#if FileExists(CompilerPath + "Languages\Bulgarian.isl")
Name: "bg"; MessagesFile: "compiler:Languages\Bulgarian.isl"
#endif
#if FileExists(CompilerPath + "Languages\Catalan.isl")
Name: "ca"; MessagesFile: "compiler:Languages\Catalan.isl"
#endif
#if FileExists(CompilerPath + "Languages\Corsican.isl")
Name: "co"; MessagesFile: "compiler:Languages\Corsican.isl"
#endif
#if FileExists(CompilerPath + "Languages\Czech.isl")
Name: "cs"; MessagesFile: "compiler:Languages\Czech.isl"
#endif
#if FileExists(CompilerPath + "Languages\Danish.isl")
Name: "da"; MessagesFile: "compiler:Languages\Danish.isl"
#endif
#if FileExists(CompilerPath + "Languages\Dutch.isl")
Name: "nl"; MessagesFile: "compiler:Languages\Dutch.isl"
#endif
#if FileExists(CompilerPath + "Languages\Finnish.isl")
Name: "fi"; MessagesFile: "compiler:Languages\Finnish.isl"
#endif
#if FileExists(CompilerPath + "Languages\French.isl")
Name: "fr"; MessagesFile: "compiler:Languages\French.isl"
#endif
#if FileExists(CompilerPath + "Languages\German.isl")
Name: "de"; MessagesFile: "compiler:Languages\German.isl"
#endif
#if FileExists(CompilerPath + "Languages\Hebrew.isl")
Name: "he"; MessagesFile: "compiler:Languages\Hebrew.isl"
#endif
#if FileExists(CompilerPath + "Languages\Hungarian.isl")
Name: "hu"; MessagesFile: "compiler:Languages\Hungarian.isl"
#endif
#if FileExists(CompilerPath + "Languages\Italian.isl")
Name: "it"; MessagesFile: "compiler:Languages\Italian.isl"
#endif
#if FileExists(CompilerPath + "Languages\Japanese.isl")
Name: "ja"; MessagesFile: "compiler:Languages\Japanese.isl"
#endif
#if FileExists(CompilerPath + "Languages\Korean.isl")
Name: "ko"; MessagesFile: "compiler:Languages\Korean.isl"
#endif
#if FileExists(CompilerPath + "Languages\Norwegian.isl")
Name: "no"; MessagesFile: "compiler:Languages\Norwegian.isl"
#endif
#if FileExists(CompilerPath + "Languages\Polish.isl")
Name: "pl"; MessagesFile: "compiler:Languages\Polish.isl"
#endif
#if FileExists(CompilerPath + "Languages\Portuguese.isl")
Name: "pt"; MessagesFile: "compiler:Languages\Portuguese.isl"
#endif
#if FileExists(CompilerPath + "Languages\Russian.isl")
Name: "ru"; MessagesFile: "compiler:Languages\Russian.isl"
#endif
#if FileExists(CompilerPath + "Languages\Slovak.isl")
Name: "sk"; MessagesFile: "compiler:Languages\Slovak.isl"
#endif
#if FileExists(CompilerPath + "Languages\Slovenian.isl")
Name: "sl"; MessagesFile: "compiler:Languages\Slovenian.isl"
#endif
#if FileExists(CompilerPath + "Languages\Swedish.isl")
Name: "sv"; MessagesFile: "compiler:Languages\Swedish.isl"
#endif
#if FileExists(CompilerPath + "Languages\Tamil.isl")
Name: "ta"; MessagesFile: "compiler:Languages\Tamil.isl"
#endif
#if FileExists(CompilerPath + "Languages\Thai.isl")
Name: "th"; MessagesFile: "compiler:Languages\Thai.isl"
#endif
#if FileExists(CompilerPath + "Languages\Turkish.isl")
Name: "tr"; MessagesFile: "compiler:Languages\Turkish.isl"
#endif
#if FileExists(CompilerPath + "Languages\Ukrainian.isl")
Name: "uk"; MessagesFile: "compiler:Languages\Ukrainian.isl"
#endif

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
