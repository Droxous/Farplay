; SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
;
; The Windows installer. Built by make-installer.cmake, which passes in:
;   VERSION  the version, such as 0.2.0
;   SOURCE   the folder with the files to install
;   REMOVE   a script that removes exactly those files again
;   OUTPUT   the installer to write
;
; It installs for the current user only, so it needs no administrator, and an update is
; the next version's installer started over it. Settings and paired consoles are not in
; the program's folder and stay, also when Farplay is removed.

Unicode true
!include "MUI2.nsh"
!include "WinVer.nsh"
!include "x64.nsh"
!include "FileFunc.nsh"

!define UNINSTALL_KEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\Farplay"

Name "Farplay"
BrandingText "Farplay ${VERSION}"
OutFile "${OUTPUT}"
RequestExecutionLevel user
InstallDir "$LOCALAPPDATA\Programs\Farplay"
InstallDirRegKey HKCU "Software\Farplay" "InstallDir"
SetCompressor /SOLID lzma
ManifestDPIAware true

VIProductVersion "${VERSION}.0"
VIAddVersionKey "ProductName" "Farplay"
VIAddVersionKey "FileDescription" "Farplay Setup"
VIAddVersionKey "FileVersion" "${VERSION}"
VIAddVersionKey "ProductVersion" "${VERSION}"
VIAddVersionKey "LegalCopyright" "AGPL-3.0"

!define MUI_ICON "farplay.ico"
!define MUI_UNICON "farplay.ico"
!define MUI_ABORTWARNING
!define MUI_COMPONENTSPAGE_NODESC
!define MUI_FINISHPAGE_RUN "$INSTDIR\Farplay.exe"
!define MUI_FINISHPAGE_RUN_TEXT "Start Farplay"

!insertmacro MUI_PAGE_COMPONENTS
!insertmacro MUI_PAGE_DIRECTORY
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_PAGE_FINISH
!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES
!insertmacro MUI_LANGUAGE "English"

; Windows doesn't let anyone replace a program that is running
!macro WAIT_UNTIL_CLOSED
	retry:
	IfFileExists "$INSTDIR\Farplay.exe" 0 closed
	ClearErrors
	FileOpen $0 "$INSTDIR\Farplay.exe" a
	IfErrors 0 free
		MessageBox MB_RETRYCANCEL|MB_ICONEXCLAMATION "Farplay is still running. Please close it, then try again." /SD IDCANCEL IDRETRY retry
		SetErrorLevel 2
		Quit
	free:
	FileClose $0
	closed:
!macroend

Function .onInit
	${IfNot} ${RunningX64}
	${OrIfNot} ${AtLeastWin10}
		MessageBox MB_OK|MB_ICONSTOP "Farplay needs a 64-bit Windows 10 or newer." /SD IDOK
		SetErrorLevel 2
		Quit
	${EndIf}
FunctionEnd

Section "Farplay" SecMain
	SectionIn RO
	!insertmacro WAIT_UNTIL_CLOSED

	; The version that is there goes first, so nothing of it is left over
	IfFileExists "$INSTDIR\Uninstall.exe" 0 +2
		ExecWait '"$INSTDIR\Uninstall.exe" /S _?=$INSTDIR'

	SetOutPath "$INSTDIR"
	ClearErrors
	File /r "${SOURCE}/*"
	WriteUninstaller "$INSTDIR\Uninstall.exe"
	CreateShortcut "$SMPROGRAMS\Farplay.lnk" "$INSTDIR\Farplay.exe"

	WriteRegStr HKCU "Software\Farplay" "InstallDir" "$INSTDIR"
	WriteRegStr HKCU "${UNINSTALL_KEY}" "DisplayName" "Farplay"
	WriteRegStr HKCU "${UNINSTALL_KEY}" "DisplayVersion" "${VERSION}"
	WriteRegStr HKCU "${UNINSTALL_KEY}" "DisplayIcon" "$INSTDIR\Farplay.exe"
	WriteRegStr HKCU "${UNINSTALL_KEY}" "Publisher" "Farplay"
	WriteRegStr HKCU "${UNINSTALL_KEY}" "URLInfoAbout" "https://github.com/Droxous/Farplay"
	WriteRegStr HKCU "${UNINSTALL_KEY}" "InstallLocation" "$INSTDIR"
	WriteRegStr HKCU "${UNINSTALL_KEY}" "UninstallString" '"$INSTDIR\Uninstall.exe"'
	WriteRegStr HKCU "${UNINSTALL_KEY}" "QuietUninstallString" '"$INSTDIR\Uninstall.exe" /S'
	WriteRegDWORD HKCU "${UNINSTALL_KEY}" "NoModify" 1
	WriteRegDWORD HKCU "${UNINSTALL_KEY}" "NoRepair" 1
	${GetSize} "$INSTDIR" "/S=0K" $0 $1 $2
	WriteRegDWORD HKCU "${UNINSTALL_KEY}" "EstimatedSize" $0
SectionEnd

Section "Shortcut on the desktop" SecDesktop
	CreateShortcut "$DESKTOP\Farplay.lnk" "$INSTDIR\Farplay.exe"
SectionEnd

Section "Uninstall"
	!insertmacro WAIT_UNTIL_CLOSED
	; Only what was installed: the folder may have been chosen by the user and hold more
	!include "${REMOVE}"
	Delete "$INSTDIR\Uninstall.exe"
	Delete "$SMPROGRAMS\Farplay.lnk"
	Delete "$DESKTOP\Farplay.lnk"
	SetOutPath "$TEMP"
	RMDir "$INSTDIR"
	DeleteRegKey HKCU "${UNINSTALL_KEY}"
	DeleteRegKey HKCU "Software\Farplay"
SectionEnd
