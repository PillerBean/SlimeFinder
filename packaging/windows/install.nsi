; SlimeFinder 安装脚本（NSIS 3.x）—— v3.5.0 首个正式版
; 用法：makensis install.nsi   （或用 scripts\release\build_installer.ps1 一步完成）
;
; 任务书要点（v3.5.0）：
;   * 全机器安装：默认 $PROGRAMFILES64\SlimeFinder，安装时可自选路径；需要 UAC（RequestExecutionLevel admin）
;   * 快捷方式：开始菜单（所有用户，必需）+ 桌面（当前用户，可选，见组件页）
;   * 依赖全部内置：Qt 运行时 / OpenCL 加载器 / VC++ 运行时（app-local，已在 dist 目录内）
;   * 带卸载程序，出现在「应用和功能」；卸载删除程序文件 + 快捷方式 + 注册表项 + 用户配置 + 缓存
;   * 旧版处理：发现旧 config.json / 旧 slime_cache.slimecache 时**改名保留**（*.legacy），
;     程序不会自动加载（它只认原名），用户可用程序内的「导入缓存」手动恢复
;   * 运行环境（v3.14.1）：安装前强制校验 64 位 Windows + Windows 10 1809（build 17763）以上 +
;     安装盘 ≥ 300 MB 可用空间，不满足则弹出本地化提示并拒绝安装；Windows 7/8/8.1 不受支持

Unicode true
!include "MUI2.nsh"
!include "FileFunc.nsh"
!include "nsDialogs.nsh"
!include "LogicLib.nsh"
!include "x64.nsh"
!include "WinVer.nsh"

; Branding: use the SlimeFinder mark for the installer/uninstaller and shortcuts.
!define MUI_ICON "..\..\assets\appicon.ico"
!define MUI_UNICON "..\..\assets\appicon.ico"
!define MUI_ABORTWARNING


!define APP_NAME "史莱姆区块查找器"
!define APP_KEY "SlimeFinder"
!define APP_VERSION "3.18.1.10"
!define APP_EXE "SlimeFinder.exe"
; v3.15.5: 给 Setup.exe 写入文件版本属性，避免“应用和功能/文件属性”缺版本信息
VIProductVersion "${APP_VERSION}"
VIAddVersionKey "ProductName" "SlimeFinder"
VIAddVersionKey "FileDescription" "SlimeFinder Setup"
VIAddVersionKey "FileVersion" "${APP_VERSION}"
VIAddVersionKey "ProductVersion" "${APP_VERSION}"
VIAddVersionKey "CompanyName" "PillerBean"
VIAddVersionKey "LegalCopyright" "PolyForm Noncommercial 1.0.0"
!define APP_PUBLISHER "SlimeFinder"
!define SOURCE_DIR "..\..\dist\SlimeFinder"
!define UNINST_KEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\${APP_KEY}"

; v3.14.1：安装前运行环境基线（.onInit 与安装 Section 中强制检查）
;   * 仅 64 位 Windows；Windows 10 1809（build 17763）或更高（Qt 6 不支持 Windows 7/8/8.1）
;   * 安装盘至少 300 MB 可用空间
;   * VC++ 运行时已 app-local 随包提供，无需系统级 VC++ 检测
!define WIN10_1809_BUILD 17763
!define MIN_DISK_MB 300

; v3.14.1：安装前环境检查的提示文本。
; NSIS 限制：语言表在 .onInit 之后才按 $LANGUAGE 重新初始化，因此在 .onInit 内用
;   $(LangString) 取到的永远是“启动时按系统语言检测”的语言（非中文系统会回退到第一种语言）。
;   为保证“简中为默认、非中文语言显示对应英文/繁体”，这里按 $LANGUAGE 变量显式选文本，
;   由 ShowEnvError 统一弹出（语言选择框关闭后 $LANGUAGE 已反映用户选择）。
!define ERR_ENV_X64_2052 "SlimeFinder 仅支持 64 位（x64）Windows。$\r$\n当前系统不是 64 位 Windows，无法运行本程序，安装已取消。"
!define ERR_ENV_X64_1028 "SlimeFinder 僅支援 64 位元（x64）Windows。$\r$\n目前系統不是 64 位元 Windows，無法執行本程式，安裝已取消。"
!define ERR_ENV_X64_1033 "SlimeFinder requires a 64-bit (x64) version of Windows.$\r$\nThis PC is not running 64-bit Windows, so installation cannot continue."
!define ERR_ENV_WIN_2052 "SlimeFinder 需要 Windows 10 1809（内部版本 17763）或更高版本。$\r$\n当前系统版本过低，安装已取消。Windows 7 / 8 / 8.1 不受支持。"
!define ERR_ENV_WIN_1028 "SlimeFinder 需要 Windows 10 1809（組建 17763）或更新版本。$\r$\n目前系統版本過舊，安裝已取消。Windows 7 / 8 / 8.1 不受支援。"
!define ERR_ENV_WIN_1033 "SlimeFinder requires Windows 10 version 1809 (build 17763) or later.$\r$\nThis Windows version is too old, so installation cannot continue. Windows 7 / 8 / 8.1 are not supported."
!define ERR_ENV_DISK_2052 "安装盘可用空间不足。$\r$\nSlimeFinder 需要至少 300 MB 可用空间；请清理磁盘或选择其他安装位置后重试。"
!define ERR_ENV_DISK_1028 "安裝磁碟可用空間不足。$\r$\nSlimeFinder 需要至少 300 MB 可用空間；請清理磁碟或選擇其他安裝位置後重試。"
!define ERR_ENV_DISK_1033 "Not enough free disk space on the installation drive.$\r$\nSlimeFinder requires at least 300 MB of free space; free up disk space or choose another install location and try again."

Name "${APP_NAME} ${APP_VERSION}"
OutFile "..\..\dist\SlimeFinder-${APP_VERSION}-Setup.exe"
InstallDir "$PROGRAMFILES64\${APP_KEY}"
InstallDirRegKey HKLM "Software\${APP_KEY}" "InstallDir"
RequestExecutionLevel admin
SetCompressor /SOLID lzma

; v3.12.1：安装语言选择（也会作为程序首次启动语言）
Page custom LanguageHintPageCreate LanguageHintPageLeave

; 页面：欢迎 → 选择安装目录 → 组件（桌面快捷方式可选） → 安装 → 完成
!insertmacro MUI_PAGE_WELCOME
!insertmacro MUI_PAGE_DIRECTORY
!insertmacro MUI_PAGE_COMPONENTS
!insertmacro MUI_PAGE_INSTFILES
!define MUI_FINISHPAGE_RUN "$INSTDIR\${APP_EXE}"
!insertmacro MUI_PAGE_FINISH

!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES

!insertmacro MUI_LANGUAGE "SimpChinese"
!insertmacro MUI_LANGUAGE "TradChinese"
!insertmacro MUI_LANGUAGE "English"

Function .onInit
    ; 语言选择（保持原有行为：按系统语言预选，支持命令行 /LANG= 指定）
    !insertmacro MUI_LANGDLL_DISPLAY

    ; ==================== v3.14.1：安装前运行环境检查 ====================
    ; 基线：64 位 Windows + Windows 10 1809（build 17763）以上 + 安装盘 ≥ 300 MB。
    ; Windows 7 / 8 / 8.1 不受支持（Qt 6 最低要求 Windows 10）。
    ; 任一条件不满足：弹出本地化提示后退出（退出码 2/3/4，便于自动化识别）。
    ; 静默安装时 MessageBox 的 /SD IDOK 不弹窗，但同样会退出，不会继续安装。

    ; ---- 1) 仅 64 位 Windows ----
    ; 标准 NSIS 安装器是 32 位进程：在 64 位 Windows 上经 WOW64 运行时 ${RunningX64} 为真，
    ; 纯 32 位系统为假。
    ${IfNot} ${RunningX64}
        StrCpy $R0 "X64"
        Call ShowEnvError
        SetErrorLevel 2
        Quit
    ${EndIf}

    ; ---- 2) Windows 10 1809（build 17763）或更高 ----
    ; AtLeastWin10 先排除 Windows 10 之前的系统（Win7/8/8.1）；它只判断主版本 10.0，
    ; 再读注册表 CurrentBuildNumber 精确校验 1809 的 build 17763。
    ; 键缺失或值不是有效数字时 IntOp 解析为 0，一律按“不满足”处理。
    ${IfNot} ${AtLeastWin10}
        StrCpy $R0 "WIN"
        Call ShowEnvError
        SetErrorLevel 3
        Quit
    ${EndIf}
    ReadRegStr $0 HKLM "SOFTWARE\Microsoft\Windows NT\CurrentVersion" "CurrentBuildNumber"
    StrCpy $1 0
    ${If} $0 != ""
        IntOp $1 $0 + 0
    ${EndIf}
    ${If} $1 < ${WIN10_1809_BUILD}
        StrCpy $R0 "WIN"
        Call ShowEnvError
        SetErrorLevel 3
        Quit
    ${EndIf}

    ; ---- 3) 安装盘可用空间 ≥ 300 MB（目录页选好路径后会在安装 Section 再校验一次）----
    Call CheckDiskSpace
FunctionEnd

; 检查 $INSTDIR 所在磁盘可用空间是否 ≥ ${MIN_DISK_MB} MB，不足则提示并退出。
; 全新安装时 $INSTDIR 可能尚不存在：只取盘根（GetRoot）后查询，避免 ${DriveSpace}
; 因安装目录不存在而失败；无法确定盘符或读取磁盘信息（UNC 路径/权限异常）时不阻断安装。
Function CheckDiskSpace
    ${GetRoot} "$INSTDIR" $0
    ${If} $0 == ""
        DetailPrint "无法确定安装盘根目录，跳过可用空间检查 / cannot determine install drive root"
        Return
    ${EndIf}
    StrCpy $0 "$0\"
    ClearErrors
    ${DriveSpace} "$0" "/D=F /S=M" $1
    ${If} ${Errors}
        DetailPrint "无法读取安装盘可用空间，跳过检查 / cannot read free disk space: $0"
        Return
    ${EndIf}
    ${If} $1 < ${MIN_DISK_MB}
        StrCpy $R0 "DISK"
        Call ShowEnvError
        SetErrorLevel 4
        Quit
    ${EndIf}
FunctionEnd

; 按 $LANGUAGE 选择文本并弹出环境检查失败提示；$R0 = X64 | WIN | DISK（调用方负责 SetErrorLevel/Quit）。
; 简体中文为默认；语言选择框选了繁体/英文时显示对应语言。
Function ShowEnvError
    ${If} $LANGUAGE == 1033
        StrCpy $R1 "${ERR_ENV_X64_1033}"
        ${If} $R0 == "WIN"
            StrCpy $R1 "${ERR_ENV_WIN_1033}"
        ${ElseIf} $R0 == "DISK"
            StrCpy $R1 "${ERR_ENV_DISK_1033}"
        ${EndIf}
    ${ElseIf} $LANGUAGE == 1028
        StrCpy $R1 "${ERR_ENV_X64_1028}"
        ${If} $R0 == "WIN"
            StrCpy $R1 "${ERR_ENV_WIN_1028}"
        ${ElseIf} $R0 == "DISK"
            StrCpy $R1 "${ERR_ENV_DISK_1028}"
        ${EndIf}
    ${Else}
        StrCpy $R1 "${ERR_ENV_X64_2052}"
        ${If} $R0 == "WIN"
            StrCpy $R1 "${ERR_ENV_WIN_2052}"
        ${ElseIf} $R0 == "DISK"
            StrCpy $R1 "${ERR_ENV_DISK_2052}"
        ${EndIf}
    ${EndIf}
    MessageBox MB_ICONSTOP|MB_OK "$R1" /SD IDOK
FunctionEnd

LangString SEC_MAIN 2052 "主程序（必需）"
LangString SEC_DESKTOP 2052 "桌面快捷方式（可选）"
LangString SEC_MAIN 1028 "主程式（必要）"
LangString SEC_DESKTOP 1028 "桌面捷徑（選用）"
LangString SEC_MAIN 1033 "Main program (required)"
LangString SEC_DESKTOP 1033 "Desktop shortcut (optional)"

Function LanguageHintPageCreate
    nsDialogs::Create 1018
    Pop $0
    ${If} $LANGUAGE == 1028
        ${NSD_CreateLabel} 0 0 100% 72u "您選擇的安裝語言將作為程式首次啟動語言；之後可在「設定 → 一般 → 介面語言」修改。"
    ${ElseIf} $LANGUAGE == 1033
        ${NSD_CreateLabel} 0 0 100% 72u "The setup language will be used as the app's first-start language. You can change it later in Settings → General → Language."
    ${Else}
        ${NSD_CreateLabel} 0 0 100% 72u "您选择的安装语言将作为程序首次启动语言；之后可在「设置 → 通用 → 界面语言」修改。"
    ${EndIf}
    Pop $1
    nsDialogs::Show
FunctionEnd

Function LanguageHintPageLeave
FunctionEnd

Section "$(SEC_MAIN)" SecMain
    SectionIn RO

    ; v3.14.1：用户可能在目录页改到其他盘；这里用最终 $INSTDIR 再校验一次可用空间
    Call CheckDiskSpace

    SetOutPath "$INSTDIR"

    ; v3.10.12.10：自动更新以 /UPDATE=1 启动安装器时，保留用户设置与缓存（不按全新安装重置）
    ${GetParameters} $R0
    ${GetOptions} $R0 "/UPDATE=" $R1
    IfErrors 0 +2
    StrCpy $R1 "0"

    ${If} $R1 != "1"
        ; ---- 全新安装/旧版处理（必须在写文件之前：否则新 config.json 会覆盖掉旧文件）----
        ; 旧配置：改名保留（程序只读 config.json，改名后不会被自动加载，用默认设置启动）
        IfFileExists "$INSTDIR\config.json" 0 +2
            Rename "$INSTDIR\config.json" "$INSTDIR\config.json.legacy"
        ; 旧缓存（新扩展名）：改名保留，程序不会加载
        IfFileExists "$INSTDIR\slime_cache.slimecache" 0 +2
            Rename "$INSTDIR\slime_cache.slimecache" "$INSTDIR\slime_cache.slimecache.legacy"
        ; 旧缓存（更早的扩展名，一并处理）
        IfFileExists "$INSTDIR\slime_cache.cache" 0 +2
            Rename "$INSTDIR\slime_cache.cache" "$INSTDIR\slime_cache.cache.legacy"
    ${EndIf}

    ; ---- 程序本体 + 内置依赖（Qt 运行时 / OpenCL 加载器 / VC++ 运行时 / 平台插件）----
    File /r "${SOURCE_DIR}\*.*"

    ; v3.12.1：安装语言 = 程序首次启动语言（仅全新安装，更新时保留用户配置）
    ${If} $R1 != "1"
        ${If} $LANGUAGE == 1028
            CopyFiles /SILENT "$INSTDIR\config.zh-TW.json" "$INSTDIR\config.json"
        ${ElseIf} $LANGUAGE == 1033
            CopyFiles /SILENT "$INSTDIR\config.en.json" "$INSTDIR\config.json"
        ${Else}
            CopyFiles /SILENT "$INSTDIR\config.zh.json" "$INSTDIR\config.json"
        ${EndIf}
    ${EndIf}
    Delete "$INSTDIR\config.zh.json"
    Delete "$INSTDIR\config.zh-TW.json"
    Delete "$INSTDIR\config.en.json"

    ; ---- 开始菜单 + 桌面（全机器安装 ⇒ 用「所有用户」的 shell 变量上下文）----
    ;   NSIS 没有 $COMMONPROGRAMS 常量：设置 SetShellVarContext all 后，
    ;   $SMPROGRAMS / $DESKTOP 就分别指向
    ;   C:\ProgramData\Microsoft\Windows\Start Menu\Programs 与 C:\Users\Public\Desktop
    SetShellVarContext all
    CreateDirectory "$SMPROGRAMS\${APP_NAME}"
    CreateShortCut "$SMPROGRAMS\${APP_NAME}\${APP_NAME}.lnk" "$INSTDIR\${APP_EXE}"
    CreateShortCut "$SMPROGRAMS\${APP_NAME}\卸载 ${APP_NAME}.lnk" "$INSTDIR\Uninstall.exe"

    ; ---- 注册表：安装位置 + 卸载信息（「应用和功能」入口）----
    ; v3.5.0：NSIS 生成的是 32 位安装器，默认会把 HKLM 写进 WOW6432Node；
    ;   本程序是 64 位应用 ⇒ 显式使用 64 位注册表视图（安装 + 卸载两侧都要设）。
    SetRegView 64
    WriteRegStr HKLM "Software\${APP_KEY}" "InstallDir" "$INSTDIR"
    WriteRegStr HKLM "Software\${APP_KEY}" "Version" "${APP_VERSION}"
    WriteUninstaller "$INSTDIR\Uninstall.exe"

    WriteRegStr HKLM "${UNINST_KEY}" "DisplayName" "${APP_NAME}"
    WriteRegStr HKLM "${UNINST_KEY}" "DisplayVersion" "${APP_VERSION}"
    WriteRegStr HKLM "${UNINST_KEY}" "Publisher" "${APP_PUBLISHER}"
    WriteRegStr HKLM "${UNINST_KEY}" "DisplayIcon" "$INSTDIR\${APP_EXE}"
    WriteRegStr HKLM "${UNINST_KEY}" "InstallLocation" "$INSTDIR"
    WriteRegStr HKLM "${UNINST_KEY}" "UninstallString" '"$INSTDIR\Uninstall.exe"'
    WriteRegStr HKLM "${UNINST_KEY}" "QuietUninstallString" '"$INSTDIR\Uninstall.exe" /S'
    WriteRegDWORD HKLM "${UNINST_KEY}" "NoModify" 1
    WriteRegDWORD HKLM "${UNINST_KEY}" "NoRepair" 1
    ${GetSize} "$INSTDIR" "/S=0K" $0 $1 $2
    IntFmt $0 "0x%08X" $0
    WriteRegDWORD HKLM "${UNINST_KEY}" "EstimatedSize" "$0"
SectionEnd

Section "$(SEC_DESKTOP)" SecDesktop
    CreateShortCut "$DESKTOP\${APP_NAME}.lnk" "$INSTDIR\${APP_EXE}"
SectionEnd

!insertmacro MUI_FUNCTION_DESCRIPTION_BEGIN
!insertmacro MUI_DESCRIPTION_TEXT ${SecMain} "程序本体与全部内置依赖（Qt 运行时、OpenCL 加载器、VC++ 运行时）。"
!insertmacro MUI_DESCRIPTION_TEXT ${SecDesktop} "在桌面创建快捷方式（可跳过）。"
!insertmacro MUI_FUNCTION_DESCRIPTION_END

Section "Uninstall"
    SetRegView 64       ; v3.5.0：与安装时一致，删掉 64 位视图里的键
    SetShellVarContext all ; v3.5.0：快捷方式建在「所有用户」位置，删除时也要用同一上下文
    ; 快捷方式
    Delete "$DESKTOP\${APP_NAME}.lnk"
    Delete "$SMPROGRAMS\${APP_NAME}\${APP_NAME}.lnk"
    Delete "$SMPROGRAMS\${APP_NAME}\卸载 ${APP_NAME}.lnk"
    RMDir "$SMPROGRAMS\${APP_NAME}"
    ; 注册表项（卸载信息 + 安装信息 + 文件关联）
    DeleteRegKey HKLM "${UNINST_KEY}"
    DeleteRegKey HKLM "Software\${APP_KEY}"
    DeleteRegKey HKLM "Software\Classes\SlimeFinder.CacheFile"
    ; 程序文件 + 用户配置 + 缓存 + 日志 + 崩溃转储（整目录删除）
    SetOutPath "$TEMP"
    Delete "$INSTDIR\Uninstall.exe"
    RMDir /r "$INSTDIR"
SectionEnd

