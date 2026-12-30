; Game Capture Fork installer (NSIS 3.x)
;
; Installs the unofficial fork beside the official Game Capture. Nothing here shares a name with
; the official installer (installer.nsi): its own folder, registry keys, shortcuts and firewall
; rule. It never closes, replaces or removes the official app.
;
; Build with (from native-qt):
;   makensis /DSTAGE_DIR=<staged folder> /DOUTFILE=<setup.exe> [/DFORK_BUILD=<commit>]
;            [/DVCRT_DIR=<Microsoft.VC143.CRT folder>] fork-installer.nsi

Unicode true
!include "MUI2.nsh"

!ifndef VERSION
!define VERSION "0.2.71"
!endif
!ifndef FORK_BUILD
!define FORK_BUILD "dev"
!endif
; The fork's own version, as the app shows it (for example 0.2.71-fork.1).
!ifndef FORK_VERSION
!define FORK_VERSION "${VERSION}-fork-${FORK_BUILD}"
!endif
!ifndef STAGE_DIR
!error "Pass /DSTAGE_DIR=<folder holding the staged fork>"
!endif
!ifndef OUTFILE
!define OUTFILE "dist\game-capture-fork-setup.exe"
!endif

!define APP_NAME "Game Capture Fork"
!define FIREWALL_RULE_UDP "Game Capture Fork WebRTC UDP"
!define REG_APP "Software\GameCaptureFork"
!define REG_UNINSTALL "Software\Microsoft\Windows\CurrentVersion\Uninstall\GameCaptureFork"

Name "${APP_NAME}"
OutFile "${OUTFILE}"
InstallDir "$PROGRAMFILES64\Game Capture Fork"
InstallDirRegKey HKLM "${REG_APP}" "InstallDir"
RequestExecutionLevel admin
SetCompressor /SOLID lzma

VIProductVersion "${VERSION}.0"
VIAddVersionKey "ProductName" "${APP_NAME}"
VIAddVersionKey "ProductVersion" "${FORK_VERSION}"
VIAddVersionKey "FileDescription" "Game Capture Fork (unofficial build) setup"
VIAddVersionKey "FileVersion" "${VERSION}"
VIAddVersionKey "LegalCopyright" "AGPL-3.0. Unofficial fork of Game Capture by Steve Seguin."

!define MUI_ABORTWARNING
!define MUI_ICON "resources\vdoninja.ico"
!define MUI_UNICON "resources\vdoninja.ico"
!define MUI_WELCOMEPAGE_TEXT "This installs the unofficial fork of Game Capture, version ${FORK_VERSION}.$\r$\n$\r$\nIt installs beside the official Game Capture and leaves it alone: its own folder, settings, shortcuts and Windows Firewall rule.$\r$\n$\r$\nClose the fork if it is running, then continue."

!insertmacro MUI_PAGE_WELCOME
!insertmacro MUI_PAGE_DIRECTORY
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_PAGE_FINISH

!define MUI_UNCONFIRMPAGE_TEXT_TOP "This removes the fork from the folder below. If the fork is running it will be closed, which ends any stream it is sending. Your fork settings are kept, and the official Game Capture is not touched."
!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES

!insertmacro MUI_LANGUAGE "English"

; The fork's program has the same file name as the official one, so it is closed by its full
; path. "taskkill /IM game-capture.exe" would close the official app as well.
; Setup is a 32-bit program and cannot read a 64-bit program's path through Get-Process, so the
; path comes from Win32_Process.
!macro CloseForkCopy
    nsExec::ExecToLog `powershell -NoProfile -NonInteractive -Command "Get-CimInstance Win32_Process | Where-Object { $$_.ExecutablePath -eq '$INSTDIR\game-capture.exe' } | ForEach-Object { Stop-Process -Id $$_.ProcessId -Force }"`
    Pop $0
    Sleep 800
!macroend

Function .onVerifyInstDir
    ; Greys out Install for a folder holding a Game Capture that is not the fork.
    IfFileExists "$INSTDIR\game-capture.exe" 0 ok
    IfFileExists "$INSTDIR\fork-add-firewall-rule.cmd" ok 0
    Abort
ok:
FunctionEnd

Function RemoveExistingInstall
    IfFileExists "$INSTDIR\uninstall.exe" 0 done
    ReadRegStr $1 HKLM "${REG_APP}" "InstallDir"
    StrCmp $1 "$INSTDIR" 0 done
    DetailPrint "Existing fork install detected; running its uninstaller..."
    ExecWait '"$INSTDIR\uninstall.exe" /S _?=$INSTDIR'
done:
FunctionEnd

Function AddFirewallRules
    DetailPrint "Adding the fork's Windows Firewall rule..."
    ; Only the rule for this folder is replaced. Rules for other copies of the fork (a folder
    ; copy has its own rule under the same name) and the official app's rule stay.
    nsExec::ExecToLog 'netsh advfirewall firewall delete rule name="${FIREWALL_RULE_UDP}" program="$INSTDIR\game-capture.exe"'
    Pop $0
    nsExec::ExecToLog 'netsh advfirewall firewall add rule name="${FIREWALL_RULE_UDP}" dir=in action=allow program="$INSTDIR\game-capture.exe" protocol=UDP enable=yes profile=any'
    Pop $0
    StrCmp $0 "0" firewall_added
    DetailPrint "WARNING: Windows Firewall rule could not be added (netsh result: $0)."
    MessageBox MB_ICONEXCLAMATION|MB_OK "The fork was copied, but Windows Firewall could not be configured (result: $0). Direct viewer connections may be blocked. The fork offers to add the rule when it starts." /SD IDOK
    Goto firewall_done
firewall_added:
    DetailPrint "Windows Firewall rule added for $INSTDIR\game-capture.exe."
firewall_done:
FunctionEnd

Function un.RemoveFirewallRules
    DetailPrint "Removing the fork's Windows Firewall rule for this folder..."
    nsExec::ExecToLog 'netsh advfirewall firewall delete rule name="${FIREWALL_RULE_UDP}" program="$INSTDIR\game-capture.exe"'
    Pop $0
FunctionEnd

Section "Install"
    SetShellVarContext all
    ; Refuse a folder that holds a Game Capture that is not the fork (the official app, or any
    ; other copy): every fork install carries fork-add-firewall-rule.cmd, no other copy does.
    ; Checked here as well as on the folder page, because a silent install shows no pages.
    IfFileExists "$INSTDIR\game-capture.exe" 0 folder_ok
    IfFileExists "$INSTDIR\fork-add-firewall-rule.cmd" folder_ok 0
    MessageBox MB_ICONSTOP|MB_OK "This folder holds another copy of Game Capture:$\r$\n$INSTDIR$\r$\n$\r$\nThe fork was not installed. Choose a different folder." /SD IDOK
    SetErrorLevel 3
    Abort
folder_ok:
    !insertmacro CloseForkCopy
    Call RemoveExistingInstall
    !insertmacro CloseForkCopy
    Sleep 600

    SetOutPath "$INSTDIR"
    ClearErrors
    File "${STAGE_DIR}\game-capture.exe"
    IfErrors 0 +3
    MessageBox MB_ICONSTOP|MB_OK "The fork is still running or its files are locked. Close it and run setup again."
    Abort
    File "${STAGE_DIR}\*.dll"
    File "${STAGE_DIR}\qt.conf"
    File /nonfatal "${STAGE_DIR}\vdoninja.ico"
    File /nonfatal "${STAGE_DIR}\fork-add-firewall-rule.cmd"
    File /nonfatal "${STAGE_DIR}\fork-remove-firewall-rule.cmd"
!ifdef VCRT_DIR
    ; Visual C++ runtime beside the program, so a PC without it installed can still run the fork.
    File "${VCRT_DIR}\*.dll"
!endif

    SetOutPath "$INSTDIR\tools"
    File /r "${STAGE_DIR}\tools\*.*"
    SetOutPath "$INSTDIR\ffmpeg"
    File /r "${STAGE_DIR}\ffmpeg\*.*"
    SetOutPath "$INSTDIR\platforms"
    File "${STAGE_DIR}\platforms\qwindows.dll"
    SetOutPath "$INSTDIR\styles"
    File /nonfatal "${STAGE_DIR}\styles\*.dll"
    SetOutPath "$INSTDIR\generic"
    File /nonfatal "${STAGE_DIR}\generic\*.dll"
    SetOutPath "$INSTDIR\imageformats"
    File /nonfatal "${STAGE_DIR}\imageformats\*.dll"
    SetOutPath "$INSTDIR\networkinformation"
    File /nonfatal "${STAGE_DIR}\networkinformation\*.dll"
    SetOutPath "$INSTDIR\tls"
    File "${STAGE_DIR}\tls\*.dll"
    SetOutPath "$INSTDIR"

    Call AddFirewallRules

    CreateDirectory "$SMPROGRAMS\Game Capture Fork"
    CreateShortcut "$SMPROGRAMS\Game Capture Fork\Game Capture Fork.lnk" "$INSTDIR\game-capture.exe" "" "$INSTDIR\game-capture.exe"
    CreateShortcut "$SMPROGRAMS\Game Capture Fork\Uninstall Game Capture Fork.lnk" "$INSTDIR\uninstall.exe"
    CreateShortcut "$DESKTOP\Game Capture Fork.lnk" "$INSTDIR\game-capture.exe" "" "$INSTDIR\game-capture.exe"

    WriteRegStr HKLM "${REG_APP}" "InstallDir" "$INSTDIR"
    WriteRegStr HKLM "${REG_APP}" "Build" "${FORK_BUILD}"
    WriteRegStr HKLM "${REG_UNINSTALL}" "DisplayName" "Game Capture Fork (unofficial build)"
    WriteRegStr HKLM "${REG_UNINSTALL}" "UninstallString" "$INSTDIR\uninstall.exe"
    WriteRegStr HKLM "${REG_UNINSTALL}" "InstallLocation" "$INSTDIR"
    WriteRegStr HKLM "${REG_UNINSTALL}" "DisplayVersion" "${FORK_VERSION}"
    WriteRegStr HKLM "${REG_UNINSTALL}" "DisplayIcon" "$INSTDIR\game-capture.exe"
    WriteRegStr HKLM "${REG_UNINSTALL}" "Publisher" "Private fork (not VDO.Ninja)"
    WriteRegDWORD HKLM "${REG_UNINSTALL}" "NoModify" 1
    WriteRegDWORD HKLM "${REG_UNINSTALL}" "NoRepair" 1

    WriteUninstaller "$INSTDIR\uninstall.exe"
SectionEnd

Section "Uninstall"
    SetShellVarContext all
    !insertmacro CloseForkCopy
    ; Stop before anything is removed if the program is still locked, rather than leave half
    ; an install behind.
    Delete "$INSTDIR\game-capture.exe"
    IfFileExists "$INSTDIR\game-capture.exe" 0 +4
    MessageBox MB_ICONSTOP|MB_OK "The fork is still running and could not be closed. Close it and run the uninstaller again. Nothing was removed." /SD IDOK
    SetErrorLevel 2
    Abort
    Call un.RemoveFirewallRules

    ; Only what setup put there. Settings and logs under the user's profile are kept.
    Delete "$INSTDIR\*.*"
    RMDir /r "$INSTDIR\platforms"
    RMDir /r "$INSTDIR\styles"
    RMDir /r "$INSTDIR\generic"
    RMDir /r "$INSTDIR\imageformats"
    RMDir /r "$INSTDIR\networkinformation"
    RMDir /r "$INSTDIR\tls"
    RMDir /r "$INSTDIR\ffmpeg"
    RMDir /r "$INSTDIR\tools"
    RMDir "$INSTDIR"

    Delete "$SMPROGRAMS\Game Capture Fork\Game Capture Fork.lnk"
    Delete "$SMPROGRAMS\Game Capture Fork\Uninstall Game Capture Fork.lnk"
    Delete "$DESKTOP\Game Capture Fork.lnk"
    RMDir "$SMPROGRAMS\Game Capture Fork"

    DeleteRegKey HKLM "${REG_UNINSTALL}"
    DeleteRegKey HKLM "${REG_APP}"
SectionEnd
