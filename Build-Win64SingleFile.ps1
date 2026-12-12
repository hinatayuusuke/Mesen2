#Requires -Version 5.1
<#
.SYNOPSIS
Builds the Release/x64, non-AOT single-file version of Mesen.
.DESCRIPTION
Requires the .NET 10 SDK, Visual Studio C++ v143 tools, and a Windows SDK.
NuGet access is required when packages are not already cached.
The default matches the CI single-file build and requires .NET 10 to run.
Use -SelfContained to embed the .NET runtime as well.
Native dependencies are embedded and extracted by Mesen on first launch.
C++ sources are read as UTF-8; native warnings are reported without /WX.
.EXAMPLE
powershell -ExecutionPolicy Bypass -File .\Build-Win64SingleFile.ps1
.EXAMPLE
.\Build-Win64SingleFile.ps1 -SelfContained -Rebuild
#>
[CmdletBinding()]
param(
    [string]$OutputDirectory = 'build\win64-single',
    [switch]$SelfContained,
    [switch]$Rebuild
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

function Invoke-BuildCommand {
    param([string]$Executable, [string[]]$Arguments)
    & $Executable @Arguments
    if ($LASTEXITCODE -ne 0) {
        throw "Build command failed (exit code $LASTEXITCODE): $Executable $($Arguments -join ' ')"
    }
}

$repoRoot = $PSScriptRoot
if (-not (Test-Path -LiteralPath (Join-Path $repoRoot 'UI\UI.csproj'))) {
    throw 'Keep this script in the Mesen repository root.'
}
if ([string]::IsNullOrWhiteSpace($OutputDirectory)) {
    throw 'OutputDirectory must not be empty.'
}
if (-not [IO.Path]::IsPathRooted($OutputDirectory)) {
    $OutputDirectory = Join-Path $repoRoot $OutputDirectory
}
$OutputDirectory = [IO.Path]::GetFullPath($OutputDirectory)
# Forward slashes avoid native command-line quoting problems with a trailing backslash.
$solutionDir = $repoRoot.Replace('\', '/').TrimEnd('/') + '/'
$dotnet = (Get-Command dotnet.exe -ErrorAction Stop).Source
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
if (-not (Test-Path -LiteralPath $vswhere)) {
    throw 'vswhere.exe was not found. Install Visual Studio with the C++ v143 build tools.'
}
$previousEncoding = [Console]::OutputEncoding
try {
    [Console]::OutputEncoding = [Text.UTF8Encoding]::new($false)
    $instancesJson = & $vswhere -all -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -format json -utf8
    if ($LASTEXITCODE -ne 0) { throw 'Visual Studio discovery failed.' }
}
finally { [Console]::OutputEncoding = $previousEncoding }
$instances = $instancesJson | ConvertFrom-Json
$msbuild = $null
foreach ($instance in ($instances | Sort-Object { [version]$_.installationVersion } -Descending)) {
    $candidate = Join-Path $instance.installationPath 'MSBuild\Current\Bin\amd64\MSBuild.exe'
    $toolsFile = Join-Path $instance.installationPath 'VC\Auxiliary\Build\Microsoft.VCToolsVersion.v143.default.txt'
    if ((Test-Path -LiteralPath $candidate) -and (Test-Path -LiteralPath $toolsFile)) {
        $toolsVersion = (Get-Content -LiteralPath $toolsFile -Raw).Trim()
        $compiler = Join-Path $instance.installationPath "VC\Tools\MSVC\$toolsVersion\bin\Hostx64\x64\cl.exe"
        if (Test-Path -LiteralPath $compiler) {
            $msbuild = $candidate
            break
        }
    }
}
if (-not $msbuild) {
    throw 'No Visual Studio installation has the C++ v143 x64 tools. Install the v143 component.'
}

$kitsRoot = (Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows Kits\Installed Roots' -Name KitsRoot10).KitsRoot10
$sdk = Get-ChildItem -LiteralPath (Join-Path $kitsRoot 'Include') -Directory |
    Where-Object {
        $_.Name -match '^10\.0\.\d+\.\d+$' -and
        (Test-Path -LiteralPath (Join-Path $_.FullName 'um\Windows.h')) -and
        (Test-Path -LiteralPath (Join-Path $_.FullName 'ucrt\stdio.h')) -and
        (Test-Path -LiteralPath (Join-Path $kitsRoot "Lib\$($_.Name)\um\x64\kernel32.lib")) -and
        (Test-Path -LiteralPath (Join-Path $kitsRoot "Lib\$($_.Name)\ucrt\x64\ucrt.lib"))
    } | Sort-Object { [version]$_.Name } -Descending | Select-Object -First 1
if (-not $sdk) { throw 'A complete Windows 10/11 SDK for x64 was not found.' }

$workDir = Join-Path $repoRoot 'build\win64-single-work'
$stagingDir = Join-Path $workDir ('publish-' + [guid]::NewGuid().ToString('N'))
$targetsFile = Join-Path $workDir 'BuildWin64SingleFile.targets'
$contained = $SelfContained.IsPresent.ToString().ToLowerInvariant()

Push-Location (Join-Path $repoRoot 'UI')
try {
    # Resolve UI/global.json with dotnet, independently of Visual Studio's SDK resolver.
    $sdkVersion = & $dotnet --version
    if ($LASTEXITCODE -ne 0 -or $sdkVersion -notmatch '^10\.') {
        throw 'The .NET 10 SDK required by UI/global.json could not be selected.'
    }
    Write-Host ".NET SDK: $sdkVersion"
    Write-Host "MSBuild: $msbuild"
    Write-Host "C++ compiler: $compiler"
    Write-Host "Windows SDK: $($sdk.Name) ($kitsRoot)"
    Write-Host "Self-contained: $contained"

    New-Item -ItemType Directory -Path $workDir -Force | Out-Null
    # Build the dependency archive after NuGet resolves native assets, including on
    # a clean checkout where Skia/HarfBuzz have not been copied to bin yet.
    # Override only this build; no project files or machine settings are changed.
    @'
<Project>
  <ItemDefinitionGroup Condition="'$(MSBuildProjectExtension)' == '.vcxproj'">
    <ClCompile>
      <AdditionalOptions>%(AdditionalOptions) /utf-8</AdditionalOptions>
      <TreatWarningAsError>false</TreatWarningAsError>
    </ClCompile>
  </ItemDefinitionGroup>
  <Target Name="ZipDependencies" BeforeTargets="PreBuildEvent"
          DependsOnTargets="ResolveReferences" Condition="'$(MSBuildProjectName)' == 'UI'">
    <PropertyGroup>
      <MesenBundleDirectory>$(MesenSingleFileWorkDir)/Dependencies</MesenBundleDirectory>
    </PropertyGroup>
    <ItemGroup>
      <MesenBundleFiles Include="$(ProjectDir)Dependencies/**/*" />
      <MesenBundleNative Include="@(NativeCopyLocalItems)"
        Condition="'%(NativeCopyLocalItems.Extension)' == '.dll' And ('%(NativeCopyLocalItems.Filename)' == 'libSkiaSharp' Or '%(NativeCopyLocalItems.Filename)' == 'libHarfBuzzSharp')" />
    </ItemGroup>
    <Error Condition="!Exists('$(OutDir)MesenCore.dll')" Text="MesenCore.dll is missing. Build the native core first." />
    <Error Condition="'@(MesenBundleNative->Count())' != '2'" Text="The win-x64 SkiaSharp/HarfBuzzSharp native dependencies were not resolved." />
    <RemoveDir Directories="$(MesenBundleDirectory)" />
    <MakeDir Directories="$(MesenBundleDirectory)" />
    <Copy SourceFiles="@(MesenBundleFiles)" DestinationFiles="@(MesenBundleFiles->'$(MesenBundleDirectory)/%(RecursiveDir)%(Filename)%(Extension)')" />
    <Copy SourceFiles="@(MesenBundleNative);$(OutDir)MesenCore.dll" DestinationFolder="$(MesenBundleDirectory)" />
    <ZipDirectory SourceDirectory="$(MesenBundleDirectory)" DestinationFile="$(ProjectDir)Dependencies.zip" Overwrite="true" />
  </Target>
</Project>
'@ | Set-Content -LiteralPath $targetsFile -Encoding UTF8

    $uiProperties = @(
        '-p:Configuration=Release', '-p:Platform=AnyCPU', '-p:TargetFramework=net10.0',
        "-p:SolutionDir=$solutionDir", '-p:OptimizeUi=true', '-p:PublishAot=false',
        '-p:PublishSingleFile=true', "-p:SelfContained=$contained",
        '-p:IncludeNativeLibrariesForSelfExtract=true', '-p:DebugType=None', '-p:DebugSymbols=false',
        "-p:CustomAfterMicrosoftCommonTargets=$targetsFile",
        "-p:MesenSingleFileWorkDir=$($workDir.Replace('\', '/'))"
    )
    Write-Host '[1/3] Restoring UI packages...'
    Invoke-BuildCommand $dotnet (@('restore', 'UI.csproj', '-r', 'win-x64') + $uiProperties)

    Write-Host '[2/3] Building the native core (Release/x64/v143)...'
    $nativeTarget = if ($Rebuild) { 'Rebuild' } else { 'Build' }
    # Import options through MSBuild so incremental builds track them, including PCHs.
    Write-Host 'C++ options: UTF-8 sources; warnings are reported without /WX.'
    Invoke-BuildCommand $msbuild @(
        (Join-Path $repoRoot 'InteropDLL\InteropDLL.vcxproj'), '-nologo', '-v:minimal', '-m:2', '-nr:false',
        "-t:$nativeTarget", '-p:Configuration=Release', '-p:Platform=x64', '-p:PlatformTarget=x64',
        '-p:PlatformToolset=v143', "-p:VCToolsVersion=$toolsVersion",
        "-p:WindowsTargetPlatformVersion=$($sdk.Name)", "-p:SolutionDir=$solutionDir",
        "-p:ForceImportBeforeCppTargets=$targetsFile"
    )

    Write-Host '[3/3] Publishing the single-file UI...'
    Invoke-BuildCommand $dotnet (@(
        'publish', 'UI.csproj', '--no-restore', '-c', 'Release', '-r', 'win-x64', '-o', $stagingDir
    ) + $uiProperties)
    $stagedExe = Join-Path $stagingDir 'Mesen.exe'
    if (-not (Test-Path -LiteralPath $stagedExe)) { throw 'Publish did not produce Mesen.exe.' }
    # Native NuGet packages also publish optional .pdb symbols; distribute only the EXE.
    $extraFiles = @(Get-ChildItem -LiteralPath $stagingDir -Recurse -File | Where-Object {
        $_.FullName -ne $stagedExe -and $_.Extension -ne '.pdb'
    })
    if ($extraFiles.Count -gt 0) {
        throw "Publish produced additional files; single-file validation failed: $($extraFiles.Name -join ', ')"
    }
    New-Item -ItemType Directory -Path $OutputDirectory -Force | Out-Null
    $outputExe = Join-Path $OutputDirectory 'Mesen.exe'
    Copy-Item -LiteralPath $stagedExe -Destination $outputExe -Force
    Write-Host "Build succeeded: $outputExe"
    Write-Host ('Executable size: {0:N1} MiB' -f ((Get-Item -LiteralPath $outputExe).Length / 1MB))
    if (-not $SelfContained) { Write-Host 'Running this build requires the .NET 10 x64 runtime.' }
}
finally {
    Pop-Location
    # Delete only this invocation's generated staging directory, inside our work directory.
    $resolvedStaging = [IO.Path]::GetFullPath($stagingDir)
    $resolvedWork = [IO.Path]::GetFullPath($workDir).TrimEnd('\') + '\'
    if ($resolvedStaging.StartsWith($resolvedWork, [StringComparison]::OrdinalIgnoreCase) -and
        (Test-Path -LiteralPath $resolvedStaging)) {
        Remove-Item -LiteralPath $resolvedStaging -Recurse -Force
    }
}
