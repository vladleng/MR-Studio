param(
    [ValidateSet('Studio','Live','Both')][string]$Product = 'Both',
    [string]$BuildDir = 'build/gui-compile',
    [string]$SdkRoot = 'build/sdk',
    [string]$Jobs = 'auto',
    [switch]$LocalWindows
)
$ErrorActionPreference = 'Stop'

function Invoke-Checked([string]$Tool, [string[]]$Arguments) {
    & $Tool @Arguments
    if ($LASTEXITCODE -ne 0) { throw "$Tool failed (exit $LASTEXITCODE): $($Arguments -join ' ')" }
}
if ($Jobs -eq 'auto') { $Jobs = [string][Math]::Max(4, [Math]::Min(12, [Environment]::ProcessorCount / 2)) }

$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
Push-Location -LiteralPath $root
try {
    $sdk = (Resolve-Path -LiteralPath $SdkRoot).Path
    $generator = 'Visual Studio 17 2022'
    $versionRange = '[17.0,18.0)'
    if ($LocalWindows) {
        & (Join-Path $root 'tools/Enter-DevEnvironment.ps1') -BuildToolsOnly
        $generator = 'Visual Studio 18 2026'
        $versionRange = '[18.0,19.0)'
        $lock = Get-Content -Raw -LiteralPath "$PSScriptRoot/sdk-lock.json" | ConvertFrom-Json
        foreach ($name in @('juce','vst3')) {
            $path = Join-Path $sdk $name
            if (!(Test-Path -LiteralPath "$path/.git")) { throw "Missing prepared SDK checkout: $path" }
            $sha = Invoke-Checked 'git' @('-C',$path,'rev-parse','HEAD')
            $changes = Invoke-Checked 'git' @('-C',$path,'status','--porcelain','--untracked-files=all','--ignore-submodules=none')
            if ($sha -ne $lock.$name.commit -or $changes) { throw "SDK $name must be clean and at $($lock.$name.commit)" }
        }
        if (!(Test-Path -LiteralPath "$sdk/vst3/public.sdk/source/vst/hosting/module.h")) {
            throw 'Pinned VST3 SDK submodules are missing. Prepare the SDK separately.'
        }
    }
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
    $instance = Invoke-Checked $vswhere @('-latest','-products','*','-version',$versionRange,'-requires','Microsoft.Component.MSBuild','Microsoft.VisualStudio.Component.VC.Tools.x86.x64','-property','installationPath')
    if (!$instance) { throw "MSBuild with C++ tools not found for $generator" }
    $msbuild = Join-Path $instance 'MSBuild/Current/Bin/MSBuild.exe'
    $live = if ($Product -eq 'Studio') { 'OFF' } else { 'ON' }
    Invoke-Checked 'cmake' @('-S','.','-B',$BuildDir,'-G',$generator,'-A','x64',
        "-DCMAKE_GENERATOR_INSTANCE=$instance",'-DBUILD_TESTING=OFF','-DMRS_BUILD_DESKTOP=OFF',
        "-DMRS_BUILD_LIVE=$live",'-DMRS_BUILD_ASIO=OFF','-DMRS_BUILD_ARA=OFF','-DMRS_BUILD_JUCE_UI=ON',
        '-DMRS_BUILD_VST3=ON','-DFETCHCONTENT_FULLY_DISCONNECTED=ON',
        "-DMRS_JUCE_SDK_ROOT=$sdk/juce","-DMRS_VST3_SDK_ROOT=$sdk/vst3")
    Invoke-Checked 'cmake' @('--build',$BuildDir,'--config','Release','--parallel',"$Jobs",'--target',
        'mrs_juce_assets','mrs_concept_assets','mrs_track_header_layout','mrs_live_layout','mrs_reverb_art','mrs_control_assets')
    $targets = switch ($Product) {
        'Studio' { 'MoonRiverStudioJuce' }
        'Live' { 'MRLiveJuce' }
        'Both' { 'MoonRiverStudioJuce'; 'MRLiveJuce' }
    }
    foreach ($target in $targets) {
        Invoke-Checked $msbuild @((Join-Path $BuildDir "$target.vcxproj"),'/t:ClCompile','/p:Configuration=Release',
            '/p:Platform=x64','/p:BuildProjectReferences=false',"/m:$Jobs",'/verbosity:minimal')
    }
}
finally { Pop-Location }
