[CmdletBinding()]
param()
$ErrorActionPreference = 'Stop'
$projectRoot = Split-Path -Parent $PSScriptRoot
$launcher = Join-Path $projectRoot 'tools/Start-LocalCI.cmd'
if (!(Test-Path -LiteralPath $launcher)) { throw "Missing launcher: $launcher" }
$startup = [Environment]::GetFolderPath('Startup')
$link = Join-Path $startup 'MR Studio Local CI.lnk'
$shell = New-Object -ComObject WScript.Shell
$shortcut = $shell.CreateShortcut($link)
$shortcut.TargetPath = $launcher
$shortcut.WorkingDirectory = $projectRoot
$shortcut.WindowStyle = 7
$shortcut.Description = 'MR Studio Local CI worker (background queue runner)'
$shortcut.Save()
Write-Host "Windows autostart installed: $link"
Write-Host 'Remove that shortcut to disable the autostart entry.'
