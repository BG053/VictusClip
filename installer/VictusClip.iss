; Instalador do VictusClip (Inno Setup 6). Compilar: ISCC.exe /DAppVersion=1.0.0 installer\VictusClip.iss
#ifndef AppVersion
  #define AppVersion "1.0.0"
#endif
[Setup]
AppId={{5E0B7C1A-3B52-4B0C-9C55-6E0A5E4B7D20}
AppName=VictusClip
AppVersion={#AppVersion}
AppVerName=VictusClip {#AppVersion}
AppPublisher=BG053
AppPublisherURL=https://github.com/BG053/VictusClip
AppSupportURL=https://github.com/BG053/VictusClip/issues
AppUpdatesURL=https://github.com/BG053/VictusClip/releases
AppCopyright=© 2026 BG053
VersionInfoVersion={#AppVersion}
DefaultDirName={autopf}\VictusClip
DisableProgramGroupPage=yes
DisableDirPage=auto
PrivilegesRequired=admin
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0.19041
OutputDir=Output
OutputBaseFilename=VictusClip-Setup-{#AppVersion}
SetupIconFile=..\res\icon.ico
UninstallDisplayIcon={app}\VictusClip.exe
LicenseFile=..\LICENSE
Compression=lzma2
SolidCompression=yes
WizardStyle=modern
CloseApplications=no

[Languages]
Name: "pt"; MessagesFile: "compiler:Languages\BrazilianPortuguese.isl"
Name: "en"; MessagesFile: "compiler:Default.isl"

[Tasks]
Name: "desktopicon"; Description: "Criar atalho na área de trabalho"; GroupDescription: "Atalhos:"
Name: "autostart"; Description: "Iniciar com o Windows (fica na bandeja, perto do relógio)"; GroupDescription: "Inicialização:"
Name: "fps"; Description: "Permitir que este usuário leia o FPS dos jogos (vale depois de reiniciar)"; GroupDescription: "Estatísticas na tela:"

[Files]
Source: "..\VictusClip.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\LICENSE"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
Name: "{autoprograms}\VictusClip"; Filename: "{app}\VictusClip.exe"
Name: "{autodesktop}\VictusClip"; Filename: "{app}\VictusClip.exe"; Tasks: desktopicon

[Run]
; runasoriginaluser: configura o usuario que abriu o instalador, sem privilegio de administrador
Filename: "{app}\VictusClip.exe"; Parameters: "--autostart on"; Flags: runasoriginaluser runhidden waituntilterminated; Tasks: autostart
Filename: "{app}\VictusClip.exe"; Parameters: "--autostart off"; Flags: runasoriginaluser runhidden waituntilterminated; Tasks: not autostart
Filename: "{app}\VictusClip.exe"; Parameters: "--allow-fps ""{username}"""; Flags: runhidden waituntilterminated; Tasks: fps
Filename: "{app}\VictusClip.exe"; Description: "Abrir o VictusClip agora"; Flags: runasoriginaluser postinstall nowait skipifsilent

[UninstallRun]
Filename: "{app}\VictusClip.exe"; Parameters: "--sair"; Flags: runhidden waituntilterminated; RunOnceId: "Sair"
Filename: "{app}\VictusClip.exe"; Parameters: "--autostart off"; Flags: runhidden waituntilterminated; RunOnceId: "Inicio"

[Code]
// Pede para o app aberto fechar sozinho (termina a gravacao) antes de trocar os arquivos
function PrepareToInstall(var NeedsRestart: Boolean): String;
var Code, I: Integer; W: HWND;
begin
  W := FindWindowByClassName('VictusClipMain');
  if W <> 0 then begin
    PostMessage(W, $8006, 6, 0);
    for I := 1 to 40 do begin Sleep(250); if FindWindowByClassName('VictusClipMain') = 0 then break; end;
    Sleep(500);
  end;
  if FindWindowByClassName('VictusClipMain') <> 0 then Result := 'Feche o VictusClip (ícone perto do relógio, Sair) e tente de novo.' else Result := '';
end;
