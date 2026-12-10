#requires -Version 5.1
<#
.SYNOPSIS
Builds a self-contained Windows x64 Mesen.exe.
.EXAMPLE
.\Build-Win64SingleFile.ps1
.EXAMPLE
.\Build-Win64SingleFile.ps1 -OutputDirectory 'build\my-release'
#>
[CmdletBinding()]
param(
    [string]$OutputDirectory = 'build\win64-single'
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

function Invoke-BuildCommand {
    param([string]$Executable, [string[]]$CommandArguments)
    & $Executable @CommandArguments
    if ($LASTEXITCODE -ne 0) {
        throw "Build command failed (exit code $LASTEXITCODE): $Executable"
    }
}

$projectRoot = $PSScriptRoot
$dotnetPath = (Get-Command dotnet -ErrorAction Stop).Source
$vswherePath = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
if (-not (Test-Path -LiteralPath $vswherePath)) {
    throw 'Visual Studio Installer was not found. Install Visual Studio 2022 with Desktop development with C++.'
}
$msbuildPaths = @(& $vswherePath -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -find 'MSBuild\Current\Bin\amd64\MSBuild.exe')
if ($LASTEXITCODE -ne 0 -or $msbuildPaths.Count -eq 0) {
    throw 'MSBuild with the x64 C++ toolchain was not found.'
}
$msbuildPath = $msbuildPaths[0]

if (-not [IO.Path]::IsPathRooted($OutputDirectory)) {
    $OutputDirectory = Join-Path $projectRoot $OutputDirectory
}
$OutputDirectory = [IO.Path]::GetFullPath($OutputDirectory)
$workDirectory = Join-Path $projectRoot 'build\win64-single-work'
$dependenciesDirectory = [IO.Path]::GetFullPath((Join-Path $workDirectory 'Dependencies'))
$rootPrefix = [IO.Path]::GetFullPath($projectRoot).TrimEnd('\') + '\'
if (-not $dependenciesDirectory.StartsWith($rootPrefix, [StringComparison]::OrdinalIgnoreCase)) {
    throw 'The generated dependency directory must be inside the project directory.'
}
New-Item -ItemType Directory -Path $workDirectory -Force | Out-Null
$pathFixFile = Join-Path $workDirectory 'WindowsPathFix.targets'

# Replace the original unquoted shell commands with MSBuild file operations.
# ResolveReferences supplies the native DLLs even on the first clean build.
$pathFix = @'
<Project>
  <Target Name="PreBuildWindows" BeforeTargets="PreBuildEvent"
          DependsOnTargets="ResolveReferences"
          Condition="'$(RuntimeIdentifier)' == 'win-x64' And '$(MSBuildProjectName)' == 'UI'">
    <PropertyGroup>
      <MesenBundleDirectory>__DEPENDENCIES_DIRECTORY__</MesenBundleDirectory>
    </PropertyGroup>
    <ItemGroup>
      <MesenBundleFiles Include="$(ProjectDir)Dependencies\**\*" />
      <MesenBundleSkia Include="@(NativeCopyLocalItems)" Condition="'%(NativeCopyLocalItems.Filename)' == 'libSkiaSharp'" />
      <MesenBundleHarfBuzz Include="@(NativeCopyLocalItems)" Condition="'%(NativeCopyLocalItems.Filename)' == 'libHarfBuzzSharp'" />
    </ItemGroup>
    <Error Condition="!Exists('$(OutDir)MesenCore.dll')" Text="MesenCore.dll is missing. Build the solution before publishing the UI." />
    <Error Condition="'@(MesenBundleSkia)' == '' Or '@(MesenBundleHarfBuzz)' == ''" Text="Native graphics dependencies were not resolved. Restore NuGet packages first." />
    <RemoveDir Directories="$(MesenBundleDirectory)" />
    <MakeDir Directories="$(MesenBundleDirectory)" />
    <Copy SourceFiles="@(MesenBundleFiles)" DestinationFiles="@(MesenBundleFiles->'$(MesenBundleDirectory)\%(RecursiveDir)%(Filename)%(Extension)')" />
    <Copy SourceFiles="@(MesenBundleSkia);@(MesenBundleHarfBuzz);$(OutDir)MesenCore.dll" DestinationFolder="$(MesenBundleDirectory)" />
    <ZipDirectory SourceDirectory="$(MesenBundleDirectory)" DestinationFile="$(ProjectDir)Dependencies.zip" Overwrite="true" />
  </Target>
</Project>
'@
$pathFix = $pathFix.Replace('__DEPENDENCIES_DIRECTORY__', [Security.SecurityElement]::Escape($dependenciesDirectory))
Set-Content -LiteralPath $pathFixFile -Value $pathFix -Encoding UTF8

$commonProperties = @(
    '-p:TargetFramework=net8.0'
    '-p:SelfContained=true'
    '-p:PublishAot=false'
    '-p:OptimizeUi=true'
    '-p:PublishSingleFile=true'
    '-p:IncludeNativeLibrariesForSelfExtract=true'
)
$pathFixProperty = "-p:CustomAfterMicrosoftCommonTargets=$pathFixFile"

Push-Location -LiteralPath $projectRoot
try {
    Write-Host '[1/3] Restoring NuGet packages...'
    Invoke-BuildCommand $dotnetPath (@('restore', 'Mesen.sln', '-r', 'win-x64', '-p:BuildWithNetFrameworkHostedCompiler=true') + $commonProperties)

    Write-Host '[2/3] Building the C++ core and UI (Release/x64)...'
    Invoke-BuildCommand $msbuildPath (@('Mesen.sln', '-nologo', '-m', '-t:UI', '-p:Configuration=Release', '-p:Platform=x64', '-verbosity:minimal', $pathFixProperty) + $commonProperties)

    Write-Host '[3/3] Publishing the self-contained single-file executable...'
    $solutionDirectory = $projectRoot.Replace('\', '/').TrimEnd('/') + '/'
    Invoke-BuildCommand $dotnetPath (@(
        'publish', 'UI/UI.csproj', '--no-restore', '-c', 'Release', '-r', 'win-x64'
        '-p:Platform=Any CPU', '-p:DebugType=None', '-p:DebugSymbols=false'
        "-p:SolutionDir=$solutionDirectory", $pathFixProperty, '-o', $OutputDirectory
    ) + $commonProperties)

    $executablePath = Join-Path $OutputDirectory 'Mesen.exe'
    if (-not (Test-Path -LiteralPath $executablePath)) {
        throw "The executable was not generated: $executablePath"
    }
    Write-Host "Build succeeded: $executablePath"
} finally {
    Pop-Location
}
