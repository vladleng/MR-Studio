param([string]$Build='build/windows',[string]$Output='build/package',[switch]$Ara,[switch]$LiveOnly,[switch]$StudioOnly,[switch]$StageOnly,[string]$PreparedInput)
$ErrorActionPreference='Stop'
. (Join-Path $PSScriptRoot 'Package-Inputs.ps1')
if($StageOnly -and $PreparedInput){throw 'Choose stage or final package'}
$sha=git rev-parse HEAD
if($LASTEXITCODE){throw 'Cannot identify package source'}
if($LiveOnly -and $StudioOnly){throw 'Choose one application package scope'}
# Live-only packages never include ARA even when a Studio build elsewhere uses it.
if($LiveOnly -and $Ara){throw 'MR Live package must be built with ARA OFF (checks=live)'}
$packageAra=[bool]($Ara -and !$LiveOnly)
if(Test-Path -LiteralPath $Output){throw 'Package output already exists; use a new directory'}
New-Item -ItemType Directory -Path $Output | Out-Null
$application=if($LiveOnly){'MR Live'}elseif($StudioOnly){'MR Studio'}else{'MR Studio + MR Live'}
$destination=if($StageOnly){Join-Path $Output 'payload'}else{$Output}
if($StageOnly){New-Item -ItemType Directory -Path $destination | Out-Null}
$phase=if($PreparedInput){'prepared'}else{'build'}
$inputs=Get-PackageInputs $Build ([bool]$LiveOnly) ([bool]$StudioOnly) $packageAra $phase
if($PreparedInput){
 if($env:CI_TEST_RESULT -cne 'success'){throw 'Prepared input requires successful tests'}
 $prepared=Assert-PreparedPayload $PreparedInput $inputs $sha $packageAra
 foreach($name in $inputs.Keys){Copy-PackageFile (Join-Path (Join-Path $PreparedInput 'payload') $name) $destination $name}
}else{
 Assert-PackageInputs $inputs
 foreach($entry in $inputs.GetEnumerator()){Copy-PackageFile $entry.Value $destination $entry.Key}
}
$gui=Join-Path $destination $(if($LiveOnly){'MR Live.exe'}else{'Moon River Studio JUCE.exe'})
# Complete stage versions come from the Actions run name; PE FILEVERSION is numeric.
if($env:MR_STUDIO_VERSION -notmatch '^0\.[0-9]+\.[0-9]+(?:-(?:fix|Upd)[0-9]+)?$' -or
   $env:MR_LIVE_VERSION -notmatch '^0\.[0-9]+\.[0-9]+(?:-(?:fix|Upd)[0-9]+)?$'){
 throw 'Missing or invalid release banner versions'
}
$releaseLabel=if($LiveOnly){$env:MR_LIVE_VERSION}else{$env:MR_STUDIO_VERSION}
$expectedVersion=($releaseLabel -split '-')[0]
$version=(Get-Item -LiteralPath $gui).VersionInfo.FileVersion
if($version -ne $expectedVersion){throw "Unexpected Windows version $version (expected $expectedVersion)"}
if(!$LiveOnly -and !$StudioOnly){
 $liveExe=Join-Path $destination 'MR Live.exe'
 $expectedLive=($env:MR_LIVE_VERSION -split '-')[0]
 if((Get-Item -LiteralPath $liveExe).VersionInfo.FileVersion -ne $expectedLive){
  throw "Unexpected bundled MR Live Windows version (expected $expectedLive)"
 }
}
if($StageOnly){
 @{source=$sha;run=$env:GITHUB_RUN_ID;scope=$env:CHECK_SCOPE;integration=$env:INTEGRATION;ara=$packageAra;studio=$env:MR_STUDIO_VERSION;live=$env:MR_LIVE_VERSION;sdk=(Get-FileHash -LiteralPath "$PSScriptRoot/sdk-lock.json" -Algorithm SHA256).Hash;runner_image=$env:ImageVersion;files=@(Get-PayloadHashes $destination $inputs)} |
   ConvertTo-Json -Depth 5 | Set-Content -LiteralPath (Join-Path $Output 'input-manifest.json') -Encoding UTF8
 Write-Host 'Packaging binary preflight PASS (not a tested acceptance artifact)'
 return
}
@("$application $releaseLabel; source $sha; Windows Release; ARA=$packageAra; MR Live ARA=OFF",$(if($StudioOnly){'Studio-only package. MR Live is a separate installation. Keep the runtime files together.'}else{'Launch MR Live.exe directly to work in MR Live; MR Studio does not need to be opened first. MR Live restores its last saved show by default (Options: Open last show on startup); --empty-show starts a blank show. To open a show, pass its quoted .mrlive path to MR Live.exe. Keep the runtime files together; SDKs and third-party plugins are not included.'}),"Checks: $env:CI_CHECK_SCOPE",'Development acceptance artifact. See the included license notices; commercial distribution is not certified by CI.','CI results do not certify physical ASIO/MIDI/DPI performance. See run test logs for integration status.') | Set-Content -LiteralPath "$Output/README.txt" -Encoding UTF8
$env:CI_TEST_RESULT | Set-Content -LiteralPath "$Output/CI-TEST-RESULT.txt" -Encoding UTF8
$packageRoot=(Resolve-Path -LiteralPath $Output).Path
$files=@(Get-ChildItem -LiteralPath $Output -Recurse -File | Sort-Object FullName | ForEach-Object {
 @{name=[IO.Path]::GetRelativePath($packageRoot,$_.FullName).Replace('\','/');bytes=$_.Length;sha256=(Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash}
})
@{application=$application;source=$sha;version=$releaseLabel;binary_version=$version;release_label=$releaseLabel;versions=@{studio=$env:MR_STUDIO_VERSION;live=$env:MR_LIVE_VERSION};ara=$packageAra;run=$env:GITHUB_RUN_ID;tests=$env:CI_TEST_RESULT;checks=$env:CI_CHECK_SCOPE;runner_image=$(if($PreparedInput){$prepared.runner_image}else{$env:ImageVersion});sdk_lock_sha256=(Get-FileHash -LiteralPath "$PSScriptRoot/sdk-lock.json").Hash;files=$files} | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath "$Output/SHA256.json" -Encoding UTF8
foreach($file in $files){if((Get-FileHash -LiteralPath (Join-Path $Output $file.name)).Hash -ne $file.sha256){throw 'Package integrity failure'}}

& (Join-Path $PSScriptRoot 'Verify-Package.ps1') -Package $Output -ExpectedSource $sha -ExpectedVersion $releaseLabel
