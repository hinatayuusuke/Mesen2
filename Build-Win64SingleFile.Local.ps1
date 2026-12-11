#requires -Version 5.1
<#
.SYNOPSIS
Builds Windows x64 Mesen.exe using this machine's VS 2022 and .NET SDK.
.DESCRIPTION
Uses VS 2022/v143 for the C++ solution dependencies and dotnet publish for
the net8.0 UI. This allows the installed .NET 10 SDK to compile the UI
without requiring VS 2022 to host that SDK. No .NET 8 SDK is required.
The output contains the .NET runtime and native libraries in one executable.
Mesen extracts its embedded dependencies into its settings folder at runtime.
.EXAMPLE
.\Build-Win64SingleFile.Local.ps1
.EXAMPLE
.\Build-Win64SingleFile.Local.ps1 -OutputDirectory 'build\my-release'
.EXAMPLE
.\Build-Win64SingleFile.Local.ps1 -CheckOnly
#>
[CmdletBinding()]
param(
    [string]$OutputDirectory = 'build\win64-single-local',
    [switch]$CheckOnly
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

if ($env:OS -ne 'Windows_NT' -or -not [Environment]::Is64BitProcess) {
    throw 'Run this script in 64-bit PowerShell on Windows.'
}

$projectRoot = $PSScriptRoot
$dotnetPath = (Get-Command dotnet -CommandType Application -ErrorAction Stop).Source
$vswherePath = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
if (-not (Test-Path -LiteralPath $vswherePath -PathType Leaf)) {
    throw 'Visual Studio Installer was not found. Install VS 2022 with Desktop development with C++.'
}
$msbuildPaths = @(& $vswherePath -latest -version '[17.0,18.0)' -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -find 'MSBuild\Current\Bin\amd64\MSBuild.exe')
if ($LASTEXITCODE -ne 0 -or $msbuildPaths.Count -eq 0) {
    throw 'VS 2022 MSBuild with the v143 C++ toolchain was not found.'
}
$msbuildPath = $msbuildPaths[0]

Push-Location -LiteralPath $projectRoot
try {
    $sdkOutput = @(& $dotnetPath --version)
    if ($LASTEXITCODE -ne 0 -or $sdkOutput.Count -eq 0) {
        throw 'A working .NET SDK (8.0 or later) is required.'
    }
    $sdkVersion = $sdkOutput[-1].Trim()
    if ([version]($sdkVersion.Split('-')[0]) -lt [version]'8.0') {
        throw "The selected .NET SDK is too old: $sdkVersion"
    }

    $solutionDirectory = $projectRoot.Replace('\', '/').TrimEnd('/') + '/'
    # Query the native project so SDK/toolset discovery works with custom install paths.
    $nativeProperties = @(
        '-p:Configuration=Release', '-p:Platform=x64', '-p:PlatformToolset=v143'
        "-p:SolutionDir=$solutionDirectory"
    )
    $probe = @(& $msbuildPath 'InteropDLL\InteropDLL.vcxproj' '-nologo' @nativeProperties '-getProperty:VCToolsInstallDir,WindowsSDK_LibraryPath_x64')
    if ($LASTEXITCODE -ne 0) {
        throw "C++ environment detection failed: $($probe -join [Environment]::NewLine)"
    }
    $nativeEnvironment = ($probe -join [Environment]::NewLine | ConvertFrom-Json).Properties
    $compiler = Join-Path $nativeEnvironment.VCToolsInstallDir 'bin\Hostx64\x64\cl.exe'
    $sdkLibraryDirectory = $nativeEnvironment.WindowsSDK_LibraryPath_x64.Split(';')[0]
    $sdkLibrary = Join-Path $sdkLibraryDirectory 'kernel32.lib'
    if (-not (Test-Path -LiteralPath $compiler -PathType Leaf) -or -not (Test-Path -LiteralPath $sdkLibrary -PathType Leaf)) {
        throw 'The v143 x64 compiler or Windows SDK x64 libraries are missing.'
    }
    Write-Host ".NET SDK: $sdkVersion ($dotnetPath)"
    Write-Host "MSBuild: $msbuildPath"
    Write-Host "C++ compiler: $compiler"
    Write-Host "Windows SDK libraries: $sdkLibraryDirectory"
    if ($CheckOnly) {
        Write-Host 'Local build prerequisites are available. NuGet connectivity is checked during restore.'
        return
    }

    if ([string]::IsNullOrWhiteSpace($OutputDirectory)) {
        throw 'OutputDirectory must not be empty.'
    }
    if (-not [IO.Path]::IsPathRooted($OutputDirectory)) {
        $OutputDirectory = Join-Path $projectRoot $OutputDirectory
    }
    $OutputDirectory = [IO.Path]::GetFullPath($OutputDirectory)
    $workDirectory = Join-Path $projectRoot 'build\win64-single-local-work'
    $dependenciesDirectory = [IO.Path]::GetFullPath((Join-Path $workDirectory 'Dependencies'))
    $rootPrefix = [IO.Path]::GetFullPath($projectRoot).TrimEnd('\') + '\'
    if (-not $dependenciesDirectory.StartsWith($rootPrefix, [StringComparison]::OrdinalIgnoreCase)) {
        throw 'The generated dependency directory must be inside the project directory.'
    }
    New-Item -ItemType Directory -Path $workDirectory -Force | Out-Null
    $pathFixFile = Join-Path $workDirectory 'WindowsPathFix.targets'

    # Preserve the original script's workaround for spaces in the checkout path.
    # ResolveReferences provides the native NuGet assets on the first clean build.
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
    <Error Condition="!Exists('$(OutDir)MesenCore.dll')" Text="MesenCore.dll is missing. Build the C++ solution dependencies before publishing the UI." />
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
        '-p:DebugType=None'
        '-p:DebugSymbols=false'
    )
    $pathFixProperty = "-p:CustomAfterMicrosoftCommonTargets=$pathFixFile"

    Write-Host '[1/3] Restoring UI packages and the self-contained .NET 8 runtime...'
    Invoke-BuildCommand $dotnetPath (@(
        'restore', 'UI\UI.csproj', '-r', 'win-x64'
        '-p:Configuration=Release', '-p:Platform=Any CPU'
    ) + $commonProperties)

    # The solution records the C++ build order. Targeting InteropDLL excludes the UI,
    # which is compiled below by the SDK's own MSBuild instead of VS 2022's MSBuild.
    Write-Host '[2/3] Building the C++ core (VS 2022 / v143 / Release / x64)...'
    Invoke-BuildCommand $msbuildPath (@(
        'Mesen.sln', '-nologo', '-m', '-t:InteropDLL', '-verbosity:minimal'
    ) + $nativeProperties)

    Write-Host '[3/3] Building and publishing the self-contained single-file UI...'
    Invoke-BuildCommand $dotnetPath (@(
        'publish', 'UI\UI.csproj', '--no-restore', '-c', 'Release', '-r', 'win-x64'
        '-p:Platform=Any CPU', "-p:SolutionDir=$solutionDirectory"
        $pathFixProperty, '-o', $OutputDirectory
    ) + $commonProperties)

    $executablePath = Join-Path $OutputDirectory 'Mesen.exe'
    if (-not (Test-Path -LiteralPath $executablePath -PathType Leaf)) {
        throw "The executable was not generated: $executablePath"
    }
    Write-Host "Build succeeded: $executablePath"
    Write-Host ('Executable size: {0:N1} MiB' -f ((Get-Item -LiteralPath $executablePath).Length / 1MB))
} finally {
    Pop-Location
}
