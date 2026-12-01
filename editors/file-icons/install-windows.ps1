# Gives .mini files the Mini icon in Windows Explorer (current user only, no admin rights needed).
#
#   powershell -ExecutionPolicy Bypass -File install-windows.ps1              install
#   powershell -ExecutionPolicy Bypass -File install-windows.ps1 -Uninstall   remove
#
# From WSL:
#   powershell.exe -ExecutionPolicy Bypass -File "$(wslpath -w editors/file-icons/install-windows.ps1)"
param([switch]$Uninstall)

$ErrorActionPreference = 'Stop'
$progId  = 'MiniLang.SourceFile'
$classes = 'HKCU:\Software\Classes'
$dest    = Join-Path $env:LOCALAPPDATA 'MiniLang'
$icon    = Join-Path $dest 'mini-file.ico'

if ($Uninstall) {
    Remove-Item -Recurse -Force "$classes\.mini", "$classes\$progId" -ErrorAction SilentlyContinue
    Remove-Item -Recurse -Force $dest -ErrorAction SilentlyContinue
    Write-Host 'Removed the Mini file icon.'
} else {
    $source = Join-Path $PSScriptRoot '..\..\assets\mini-file.ico'
    if (-not (Test-Path $source)) { throw "Cannot find $source (run this script from inside the mini repository)" }

    New-Item -ItemType Directory -Force $dest | Out-Null
    Copy-Item $source $icon -Force

    # .mini  ->  MiniLang.SourceFile
    New-Item -Force "$classes\.mini" | Out-Null
    Set-ItemProperty "$classes\.mini" -Name '(default)'     -Value $progId
    Set-ItemProperty "$classes\.mini" -Name 'Content Type'  -Value 'text/plain'
    Set-ItemProperty "$classes\.mini" -Name 'PerceivedType' -Value 'text'

    # MiniLang.SourceFile: description, icon and (if VS Code is installed) "open with VS Code"
    New-Item -Force "$classes\$progId" | Out-Null
    Set-ItemProperty "$classes\$progId" -Name '(default)' -Value 'Mini source file'
    New-Item -Force "$classes\$progId\DefaultIcon" | Out-Null
    Set-ItemProperty "$classes\$progId\DefaultIcon" -Name '(default)' -Value $icon

    $code = Join-Path $env:LOCALAPPDATA 'Programs\Microsoft VS Code\Code.exe'
    if (Test-Path $code) {
        New-Item -Force "$classes\$progId\shell\open\command" | Out-Null
        Set-ItemProperty "$classes\$progId\shell\open\command" -Name '(default)' -Value ('"{0}" "%1"' -f $code)
    }

    # An earlier "Open with ... Always" choice would override the icon: clear it for .mini only.
    try {
        Remove-Item -Recurse -Force 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Explorer\FileExts\.mini\UserChoice' -ErrorAction Stop
    } catch { }

    Write-Host "Installed the Mini file icon for .mini files ($icon)."
}

# tell Explorer that file associations changed so it redraws the icons
Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class MiniShellNotify {
    [DllImport("shell32.dll")]
    public static extern void SHChangeNotify(int wEventId, uint uFlags, IntPtr dwItem1, IntPtr dwItem2);
}
'@
[MiniShellNotify]::SHChangeNotify(0x08000000, 0, [IntPtr]::Zero, [IntPtr]::Zero)
Write-Host 'If the icon does not appear right away, sign out and back in (or restart Explorer) to refresh the icon cache.'
