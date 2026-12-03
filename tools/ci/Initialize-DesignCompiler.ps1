# Load the installed x64 MSVC toolchain for Ninja. Dot-source in each step
# needing cl.exe/link.exe/rc.exe; never replace the system compiler.
$ErrorActionPreference='Stop'
$vswhere=Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
$vs=& $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if($LASTEXITCODE -or -not $vs){throw 'VS 2022 x64 compiler not found'}
$dev=Join-Path $vs 'Common7/Tools/Launch-VsDevShell.ps1'
if(!(Test-Path -LiteralPath $dev)){throw 'Visual Studio developer shell missing'}
& $dev -Arch amd64 -HostArch amd64 -SkipAutomaticLocation
foreach($tool in @('cl.exe','link.exe','rc.exe','ninja.exe','sccache.exe','cmake.exe')){
    if(!(Get-Command $tool -ErrorAction SilentlyContinue)){throw "Design toolchain missing: $tool"}
}
