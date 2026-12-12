## Windows

1) Open the solution in Visual Studio (2022 or 2026)
2) Compile as `Release`/`x64`
3) Set the startup project to the `UI` project and run

To build the Win64 single-file executable from PowerShell, run this in the repository root:

```powershell
powershell -ExecutionPolicy Bypass -File .\Build-Win64SingleFile.ps1
```

This requires the .NET 10 SDK, Visual Studio with the C++ v143 x64 build tools,
and a Windows SDK. The script discovers their installation paths automatically
and builds the native core separately from the .NET UI. NuGet access is needed
when packages are not cached. C++ sources are read as UTF-8; native warnings
remain visible but are not treated as errors. The output is `build\win64-single\Mesen.exe`.
Like the CI single-file build, this executable requires the .NET 10 x64 runtime.
Add `-SelfContained` to embed that runtime, `-Rebuild` to rebuild the native core,
or `-OutputDirectory <path>` to select another output folder. Mesen extracts its
embedded native dependencies to its settings folder when launched.

### Windows x64 RetroArch / Libretro core

```powershell
powershell -ExecutionPolicy Bypass -File .\Build-Win64Libretro.ps1
```

This uses Visual Studio C++ v143 and a Windows SDK directly; .NET, MinGW and
MSYS2 are not required. It compiles the native projects with `LIBRETRO` enabled
into `build\win64-libretro-work`, separately from the standalone application.
C++ sources are read as UTF-8 and native warnings remain visible without being
treated as errors. The C/C++ runtime is linked statically.

The script runs `Libretro/tests/turbo_smoke.cpp` with both individual-button and
bitmask input, including speed, remapping, audio/video and save-state checks.
It then creates `build\win64-libretro\Mesen2-Turbo-Win64.zip`, containing:

- `cores/mesen2_turbo_libretro.dll`
- `info/mesen2_turbo_libretro.info`
- `LICENSE` and `TURBO-ja.md`

Copy the DLL and core information to the corresponding directories configured
in **64-bit** RetroArch. `-Rebuild` rebuilds the native projects;
`-OutputDirectory <path>` selects another package folder.

## Linux

To build under Linux you need a version of Clang or GCC that supports C++17.  

Additionally, SDL2 and the [.NET 10 SDK](https://learn.microsoft.com/en-us/dotnet/core/install/linux) must also be installed.

Once SDL2 and the .NET 10 SDK are installed, run `make` to compile with Clang.  
To compile with GCC instead, use `USE_GCC=true make`.  
**Note:** Mesen usually runs faster when built with Clang instead of GCC.


## macOS

To build macOS, install SDL2 (i.e via Homebrew) and the [.NET 10 SDK](https://dotnet.microsoft.com/en-us/download/dotnet/10.0).  

Once SDL2 and the .NET 10 SDK are installed, run `make`.
