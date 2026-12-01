# Shared allowlist for preflight, staged payload and final package.
function Get-PackageInputs([string]$Build, [bool]$LiveOnly, [bool]$StudioOnly, [bool]$Ara, [string]$Phase) {
    if($LiveOnly -and ($StudioOnly -or $Ara)){throw 'Invalid package scope/ARA'}
    $inputs=[ordered]@{
        'OFL.txt'='apps/studio-juce/assets/OFL.txt'
        'Onest-OFL.txt'='apps/studio-juce/assets/Onest-OFL.txt'
        'Signalsmith-Stretch-LICENSE.txt'='third_party/signalsmith-stretch/LICENSE.txt'
        'Signalsmith-Linear-LICENSE.txt'='third_party/signalsmith-linear/LICENSE.txt'
    }
    if(!$LiveOnly){
        $inputs['mr_separation_scnet.py']='tools/separation/mr_separation_scnet.py'
        $inputs['SCNet-MIT-LICENSE.txt']='tools/separation/SCNet-MIT-LICENSE.txt'
        $inputs['mr_separation_profiles.json']='tools/separation/mr_separation_profiles.json'
        $inputs['mr_separation_worker.py']='tools/separation/worker.py'
        $inputs['mr_separation_requirements.txt']='tools/separation/requirements-cpu.txt'
        $inputs['mr_transcription_worker.py']='tools/transcription/worker.py'
        $inputs['mr_transcription_requirements.txt']='tools/transcription/requirements-cpu.txt'
    }
    if($Phase -eq 'source'){return $inputs}
    $inputs['JUCE-LICENSE.md']='build/sdk/juce/LICENSE.md'
    $inputs['PortAudio-LICENSE.txt']='build/sdk/portaudio/LICENSE.txt'
    $inputs['VST3-LICENSE.txt']='build/sdk/vst3/LICENSE.txt'
    $inputs['VST3-base-LICENSE.txt']='build/sdk/vst3/base/LICENSE.txt'
    $inputs['VST3-pluginterfaces-LICENSE.txt']='build/sdk/vst3/pluginterfaces/LICENSE.txt'
    $inputs['VST3-public-sdk-LICENSE.txt']='build/sdk/vst3/public.sdk/LICENSE.txt'
    if($Ara){
        $inputs['ARA-API-LICENSE.txt']='build/sdk/ara/ARA_API/LICENSE.txt'
        $inputs['ARA-Library-LICENSE.txt']='build/sdk/ara/ARA_Library/LICENSE.txt'
    }
    if($Phase -eq 'prepared'){
        # A retry has only the allowlisted files, never the SDK/build tree.
        $inputs['ASIO-SDK-LICENSE.txt']=''
    }else{
        $asio=@(Get-ChildItem -LiteralPath "$Build/_deps/portaudio-build" -Recurse -File -Filter LICENSE.txt | Where-Object {$_.FullName -match 'asiosdk|ASIOSDK'})
        if(!$asio.Count){throw 'ASIO license notice missing'}
        $inputs['ASIO-SDK-LICENSE.txt']=$asio[0].FullName
    }
    if($Phase -eq 'configured'){return $inputs}
    if(!$LiveOnly){$inputs['Moon River Studio JUCE.exe']=Join-Path $Build 'MoonRiverStudioJuce_artefacts/Release/Moon River Studio JUCE.exe'}
    if(!$StudioOnly){$inputs['MR Live.exe']=Join-Path $Build 'MRLiveJuce_artefacts/Release/MR Live.exe'}
    foreach($name in @('mrs_vst3_scan.exe','mrs_crash_reporter.exe')){$inputs[$name]=Join-Path $Build "Release/$name"}
    if($Ara){$inputs['mrs_ara_scan.exe']=Join-Path $Build 'Release/mrs_ara_scan.exe'}
    return $inputs
}

function Assert-PackageInputs($Inputs) {
    foreach($entry in $Inputs.GetEnumerator()){
        if(!(Test-Path -LiteralPath $entry.Value -PathType Leaf)){throw "Missing package input $($entry.Key): $($entry.Value)"}
    }
}

function Get-PayloadHashes([string]$Root, $Inputs) {
    foreach($name in $Inputs.Keys){
        $file=Get-Item -LiteralPath (Join-Path $Root $name)
        if($file.PSIsContainer -or ($file.Attributes -band [IO.FileAttributes]::ReparsePoint)){throw "Invalid payload file: $name"}
        @{name=$name;bytes=$file.Length;sha256=(Get-FileHash -LiteralPath $file.FullName -Algorithm SHA256).Hash}
    }
}

function Assert-PreparedPayload([string]$Root, $Inputs, [string]$Sha, [bool]$Ara) {
    $manifest=Get-Content -LiteralPath (Join-Path $Root 'input-manifest.json') -Raw | ConvertFrom-Json
    if($manifest.source -cne $Sha -or $manifest.run -cne $env:GITHUB_RUN_ID -or
       $manifest.scope -cne $env:CHECK_SCOPE -or $manifest.ara -ne $Ara -or
       $manifest.studio -cne $env:MR_STUDIO_VERSION -or $manifest.live -cne $env:MR_LIVE_VERSION -or
       $manifest.integration -cne $env:INTEGRATION -or
       $manifest.sdk -cne (Get-FileHash -LiteralPath "$PSScriptRoot/sdk-lock.json" -Algorithm SHA256).Hash){
        throw 'Staged payload provenance mismatch'
    }
    $payload=Join-Path $Root 'payload'
    $seen=[Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
    foreach($item in $manifest.files){
        if(!$Inputs.Contains($item.name) -or !$seen.Add($item.name)){throw "Unexpected or duplicate payload entry: $($item.name)"}
        $path=Join-Path $payload $item.name
        $file=Get-Item -LiteralPath $path
        if($file.PSIsContainer -or ($file.Attributes -band [IO.FileAttributes]::ReparsePoint) -or
           $file.Length -ne $item.bytes -or (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash -cne $item.sha256){
            throw "Staged payload integrity mismatch: $($item.name)"
        }
    }
    if($seen.Count -ne $Inputs.Count -or @(Get-ChildItem -LiteralPath $payload -Force).Count -ne $Inputs.Count){throw 'Incomplete/unmanifested staged payload'}
    return $manifest
}
