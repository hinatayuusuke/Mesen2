#Requires -Version 5.1
<#
.SYNOPSIS
Builds and tests the Windows x64 RetroArch core using Visual Studio C++ v143.
.DESCRIPTION
Requires Visual Studio with the C++ v143 x64 tools and a Windows SDK.
Reuses the native projects with LIBRETRO enabled, in a separate build directory.
No .NET SDK, MinGW, MSYS2, or external packages are required.
Runs the existing synthetic-ROM tests with both RetroPad input APIs before packaging.
C++ sources are read as UTF-8; native warnings are reported without /WX.
.EXAMPLE
powershell -ExecutionPolicy Bypass -File .\Build-Win64Libretro.ps1
#>
[CmdletBinding()]
param(
    [string]$OutputDirectory = 'build\win64-libretro',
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

function Write-NativeProject {
    param([string]$Path, [string]$ProjectGuid, [string]$ConfigurationType,
        [string]$TargetName, [string[]]$Sources, [string[]]$References, [switch]$TestHost)
    $sourceXml = ($Sources | ForEach-Object {
        '    <ClCompile Include="' + [Security.SecurityElement]::Escape($_) + '" />'
    }) -join "`r`n"
    $referenceXml = ($References | ForEach-Object {
        '    <ProjectReference Include="' + [Security.SecurityElement]::Escape($_) + '" />'
    }) -join "`r`n"
    $testOptions = if ($TestHost) {
        # Release builds must retain assertions: the test uses them for API calls too.
        '<UndefinePreprocessorDefinitions>NDEBUG</UndefinePreprocessorDefinitions>'
    } else { '' }
    $definitions = if ($TestHost) { 'WIN32;RETRO_IMPORT_SYMBOLS;%(PreprocessorDefinitions)' } else { 'WIN32;NDEBUG;%(PreprocessorDefinitions)' }
    @'
<Project DefaultTargets="Build" xmlns="http://schemas.microsoft.com/developer/msbuild/2003">
  <ItemGroup Label="ProjectConfigurations">
    <ProjectConfiguration Include="Release|x64"><Configuration>Release</Configuration><Platform>x64</Platform></ProjectConfiguration>
  </ItemGroup>
  <PropertyGroup Label="Globals"><ProjectGuid>__GUID__</ProjectGuid><WindowsTargetPlatformVersion>10.0</WindowsTargetPlatformVersion></PropertyGroup>
  <Import Project="$(VCTargetsPath)/Microsoft.Cpp.Default.props" />
  <PropertyGroup Label="Configuration">
    <ConfigurationType>__TYPE__</ConfigurationType><PlatformToolset>v143</PlatformToolset>
    <UseDebugLibraries>false</UseDebugLibraries><WholeProgramOptimization>true</WholeProgramOptimization>
  </PropertyGroup>
  <Import Project="$(VCTargetsPath)/Microsoft.Cpp.props" />
  <PropertyGroup><TargetName>__TARGET__</TargetName></PropertyGroup>
  <ItemDefinitionGroup>
    <ClCompile>
      <Optimization>MaxSpeed</Optimization><RuntimeLibrary>MultiThreaded</RuntimeLibrary>
      <LanguageStandard>stdcpp17</LanguageStandard><PrecompiledHeader>NotUsing</PrecompiledHeader>
      <PreprocessorDefinitions>__DEFINITIONS__</PreprocessorDefinitions>
      <MultiProcessorCompilation>true</MultiProcessorCompilation><WarningLevel>Level3</WarningLevel>
      __TEST_OPTIONS__
    </ClCompile>
    <Link>
      <SubSystem>Console</SubSystem><GenerateDebugInformation>false</GenerateDebugInformation>
      <LinkTimeCodeGeneration>UseLinkTimeCodeGeneration</LinkTimeCodeGeneration>
      <EnableCOMDATFolding>true</EnableCOMDATFolding><OptimizeReferences>true</OptimizeReferences>
      <AdditionalDependencies>ws2_32.lib;iphlpapi.lib;ole32.lib;oleaut32.lib;uuid.lib;winmm.lib;%(AdditionalDependencies)</AdditionalDependencies>
    </Link>
  </ItemDefinitionGroup>
  <ItemGroup>
__SOURCES__
__REFERENCES__
  </ItemGroup>
  <Import Project="$(VCTargetsPath)/Microsoft.Cpp.targets" />
</Project>
'@.Replace('__GUID__', $ProjectGuid).Replace('__TYPE__', $ConfigurationType).
        Replace('__TARGET__', $TargetName).Replace('__TEST_OPTIONS__', $testOptions).
        Replace('__DEFINITIONS__', $definitions).
        Replace('__SOURCES__', $sourceXml).Replace('__REFERENCES__', $referenceXml) |
        Set-Content -LiteralPath $Path -Encoding UTF8
}

$repoRoot = $PSScriptRoot
if (-not (Test-Path -LiteralPath (Join-Path $repoRoot 'Libretro\libretro.cpp'))) {
    throw 'Keep this script in the Mesen repository root.'
}
if ([string]::IsNullOrWhiteSpace($OutputDirectory)) { throw 'OutputDirectory must not be empty.' }
if (-not [IO.Path]::IsPathRooted($OutputDirectory)) { $OutputDirectory = Join-Path $repoRoot $OutputDirectory }
$OutputDirectory = [IO.Path]::GetFullPath($OutputDirectory)
$solutionDir = $repoRoot.Replace('\', '/').TrimEnd('/') + '/'
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
if (-not (Test-Path -LiteralPath $vswhere)) { throw 'Install Visual Studio with the C++ v143 x64 tools.' }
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
        if (Test-Path -LiteralPath $compiler) { $msbuild = $candidate; break }
    }
}
if (-not $msbuild) { throw 'No Visual Studio installation has the C++ v143 x64 tools.' }
$kitsRoot = (Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows Kits\Installed Roots' -Name KitsRoot10).KitsRoot10
$sdk = Get-ChildItem -LiteralPath (Join-Path $kitsRoot 'Include') -Directory | Where-Object {
    $_.Name -match '^10\.0\.\d+\.\d+$' -and
    (Test-Path -LiteralPath (Join-Path $_.FullName 'um\Windows.h')) -and
    (Test-Path -LiteralPath (Join-Path $_.FullName 'ucrt\stdio.h')) -and
    (Test-Path -LiteralPath (Join-Path $kitsRoot "Lib\$($_.Name)\um\x64\kernel32.lib")) -and
    (Test-Path -LiteralPath (Join-Path $kitsRoot "Lib\$($_.Name)\ucrt\x64\ucrt.lib"))
} | Sort-Object { [version]$_.Name } -Descending | Select-Object -First 1
if (-not $sdk) { throw 'A complete Windows 10/11 SDK for x64 was not found.' }

$workDir = Join-Path $repoRoot 'build\win64-libretro-work'
New-Item -ItemType Directory -Path $workDir -Force | Out-Null
$targetsFile = Join-Path $workDir 'LibretroBuild.targets'
@'
<Project>
  <PropertyGroup>
    <OutDir>$(MesenLibretroWorkDir)/bin/</OutDir>
    <IntDir>$(MesenLibretroWorkDir)/obj/$(MSBuildProjectName)/</IntDir>
  </PropertyGroup>
  <ItemDefinitionGroup>
    <ClCompile>
      <AdditionalIncludeDirectories>$(SolutionDir);$(SolutionDir)Core;$(SolutionDir)Utilities;$(SolutionDir)Libretro;%(AdditionalIncludeDirectories)</AdditionalIncludeDirectories>
      <PreprocessorDefinitions>LIBRETRO;_CRT_SECURE_NO_WARNINGS;_WINSOCK_DEPRECATED_NO_WARNINGS;%(PreprocessorDefinitions)</PreprocessorDefinitions>
      <AdditionalOptions>%(AdditionalOptions) /utf-8</AdditionalOptions>
      <TreatWarningAsError>false</TreatWarningAsError>
    </ClCompile>
  </ItemDefinitionGroup>
</Project>
'@ | Set-Content -LiteralPath $targetsFile -Encoding UTF8
$coreProject = Join-Path $workDir 'LibretroWin64.vcxproj'
$testProject = Join-Path $workDir 'LibretroSmoke.vcxproj'
$nativeReferences = @('Core','Utilities','Lua','SevenZip' | ForEach-Object { Join-Path $repoRoot "$_\$_.vcxproj" })
Write-NativeProject -Path $coreProject -ProjectGuid '{695E2F4D-E3E2-4814-9782-B96A44D34214}' `
    -ConfigurationType DynamicLibrary -TargetName mesen2_turbo_libretro `
    -Sources @((Join-Path $repoRoot 'Libretro\libretro.cpp'), (Join-Path $repoRoot 'Libretro\VfsFile.cpp')) `
    -References $nativeReferences
Write-NativeProject -Path $testProject -ProjectGuid '{F49EAD38-FCC4-4975-98F8-67849AB2E721}' `
    -ConfigurationType Application -TargetName LibretroSmoke -TestHost `
    -Sources @((Join-Path $repoRoot 'Libretro\tests\turbo_smoke.cpp')) -References @($coreProject)

Write-Host "MSBuild: $msbuild"
Write-Host "C++ compiler: $compiler"
Write-Host "Windows SDK: $($sdk.Name) ($kitsRoot)"
Write-Host '[1/3] Building the x64 Libretro DLL and its test host...'
Write-Host 'C++ options: LIBRETRO, static runtime, UTF-8 sources; warnings are reported without /WX.'
$nativeTarget = if ($Rebuild) { 'Rebuild' } else { 'Build' }
Invoke-BuildCommand $msbuild @(
    $testProject, '-nologo', '-v:minimal', '-m:2', '-nr:false', "-t:$nativeTarget",
    '-p:Configuration=Release', '-p:Platform=x64', '-p:PlatformTarget=x64',
    '-p:PlatformToolset=v143', "-p:VCToolsVersion=$toolsVersion",
    "-p:WindowsTargetPlatformVersion=$($sdk.Name)", "-p:SolutionDir=$solutionDir",
    "-p:ForceImportBeforeCppTargets=$targetsFile", "-p:MesenLibretroWorkDir=$($workDir.Replace('\', '/'))"
)

Write-Host '[2/3] Testing speed, toggle, remapping, audio, video, input and save states...'
$testRunDir = Join-Path $workDir ('tests-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $testRunDir | Out-Null
foreach ($testArguments in @('', 'mask')) {
    $launchInfo = New-Object System.Diagnostics.ProcessStartInfo
    $launchInfo.FileName = Join-Path $workDir 'bin\LibretroSmoke.exe'
    $launchInfo.Arguments = $testArguments
    $launchInfo.WorkingDirectory = $testRunDir
    $launchInfo.UseShellExecute = $false
    $launchInfo.CreateNoWindow = $true
    $launchInfo.RedirectStandardOutput = $true
    $launchInfo.RedirectStandardError = $true
    $testProcess = New-Object System.Diagnostics.Process
    $testProcess.StartInfo = $launchInfo
    try {
        [void]$testProcess.Start()
        $outputTask = $testProcess.StandardOutput.ReadToEndAsync()
        $errorTask = $testProcess.StandardError.ReadToEndAsync()
        if (-not $testProcess.WaitForExit(30000)) {
            $testProcess.Kill()
            throw "Libretro smoke test timed out: '$testArguments'"
        }
        $testOutput = $outputTask.GetAwaiter().GetResult()
        $testError = $errorTask.GetAwaiter().GetResult()
        $testName = if ($testArguments) { 'mask' } else { 'button' }
        $testLog = Join-Path $testRunDir "$testName.log"
        [IO.File]::WriteAllText($testLog, $testOutput + $testError)
        if ($testProcess.ExitCode -ne 0 -or $testOutput -notmatch 'PASS:') {
            throw "Libretro smoke test failed: '$testArguments', exit code $($testProcess.ExitCode). See $testLog"
        }
        Write-Host "$testName input: $($testOutput.Trim())"
    }
    finally { $testProcess.Dispose() }
}

Write-Host '[3/3] Packaging the core and core information...'
$coresDir = Join-Path $OutputDirectory 'cores'
$infoDir = Join-Path $OutputDirectory 'info'
New-Item -ItemType Directory -Path $coresDir,$infoDir -Force | Out-Null
$coreDll = Join-Path $coresDir 'mesen2_turbo_libretro.dll'
Copy-Item -LiteralPath (Join-Path $workDir 'bin\mesen2_turbo_libretro.dll') -Destination $coreDll -Force
Copy-Item -LiteralPath (Join-Path $repoRoot 'Libretro\mesen2_turbo_libretro.info') -Destination $infoDir -Force
foreach ($document in 'LICENSE','TURBO-ja.md') {
    Copy-Item -LiteralPath (Join-Path $repoRoot $document) -Destination $OutputDirectory -Force
}
$archivePath = Join-Path $OutputDirectory 'Mesen2-Turbo-Win64.zip'
Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem
$archiveStream = [IO.File]::Open($archivePath, [IO.FileMode]::Create)
$archive = $null
try {
    $archive = [IO.Compression.ZipArchive]::new($archiveStream, [IO.Compression.ZipArchiveMode]::Create)
    foreach ($entryName in 'cores/mesen2_turbo_libretro.dll','info/mesen2_turbo_libretro.info','LICENSE','TURBO-ja.md') {
        $sourcePath = Join-Path $OutputDirectory $entryName
        [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile($archive, $sourcePath, $entryName)
    }
}
finally {
    if ($archive) { $archive.Dispose() }
    $archiveStream.Dispose()
}
Write-Host "Build and tests succeeded: $coreDll"
Write-Host "Package: $archivePath"
Write-Host ('Core size: {0:N1} MiB' -f ((Get-Item -LiteralPath $coreDll).Length / 1MB))
