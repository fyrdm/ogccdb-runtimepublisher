# Windows counterpart of stage-engine-plugin.sh: builds the runtime as a DLL with
# only the C API (ogccdb_runtime_c.dll) and copies the engine plugin into a project,
# with that DLL, every DLL it loads that is not part of Windows, and GDAL's format
# plugins: <project>\Plugins\OgcCdbTerrain.
#
#   scripts\stage-engine-plugin.ps1 <project folder>
#
# Run it from a PowerShell with the conda environment (conda-forge: libgdal
# libgdal-jp2openjpeg pugixml cmake ninja) and the C++ compiler's x64 developer
# environment active, like the viewer's scripts\build-all.ps1. ogccdb-core is taken
# from a clone next to this one and installed to $env:OGCCDB_PREFIX (default
# ~\ogccdb-prefix). Failures are checked by exit code.
param([Parameter(Mandatory = $true)][string]$Project)

if (-not $env:CONDA_PREFIX) { throw "activate the conda environment first" }
if (-not (Get-Command cl.exe -ErrorAction SilentlyContinue)) {
    throw "cl.exe is not on PATH: load the C++ compiler's x64 developer environment first"
}
$Project = (Resolve-Path $Project).Path
if (-not (Get-ChildItem "$Project\*.uproject" -ErrorAction SilentlyContinue)) { throw "no .uproject file in $Project" }

$here = (Resolve-Path "$PSScriptRoot\..").Path
$parent = Split-Path $here
$prefix = if ($env:OGCCDB_PREFIX) { $env:OGCCDB_PREFIX } else { "$HOME\ogccdb-prefix" }
$deps = "$env:CONDA_PREFIX\Library"
$env:PATH = "$prefix\bin;$deps\bin;$env:CONDA_PREFIX;$env:PATH"

if (-not (Test-Path "$parent\ogccdb-core")) { git clone https://github.com/fyrdm/ogccdb-core.git "$parent\ogccdb-core" }

function Invoke-Checked([string]$what, [scriptblock]$cmd) {
    & $cmd
    if ($LASTEXITCODE) { throw "$what failed" }
}

Write-Host "== ogccdb-core"
$core = "$parent\ogccdb-core"
Invoke-Checked "configure ogccdb-core" { cmake -S $core -B "$core\build-release" -G Ninja -DCMAKE_BUILD_TYPE=Release `
    -DOGCCDB_BUILD_TESTS=OFF "-DCMAKE_PREFIX_PATH=$deps" "-DCMAKE_INSTALL_PREFIX=$prefix" }
Invoke-Checked "build ogccdb-core" { cmake --build "$core\build-release" }
Invoke-Checked "install ogccdb-core" { cmake --install "$core\build-release" }

Write-Host "== ogccdb-runtimepublisher (DLL)"
Invoke-Checked "configure the runtime" { cmake -S $here -B "$here\build-shared" -G Ninja -DCMAKE_BUILD_TYPE=Release `
    -DOGCCDB_RUNTIME_BUILD_SHARED_C=ON -DOGCCDB_RUNTIME_BUILD_TESTS=OFF "-DCMAKE_PREFIX_PATH=$prefix;$deps" }
Invoke-Checked "build the runtime" { cmake --build "$here\build-shared" }
$dll = "$here\build-shared\ogccdb_runtime_c.dll"
if (-not (Test-Path $dll)) { throw "$dll was not built" }

Write-Host "== plugin -> $Project\Plugins\OgcCdbTerrain"
$dest = "$Project\Plugins\OgcCdbTerrain"
$third = "$dest\Source\ThirdParty\OgcCdbRuntime"
New-Item -ItemType Directory -Force $dest | Out-Null
if (Test-Path "$dest\Source") { Remove-Item -Recurse -Force "$dest\Source" }  # Binaries, Intermediate stay
Copy-Item -Recurse "$here\plugins\OgcCdbTerrain\Source" $dest
Copy-Item "$here\plugins\OgcCdbTerrain\OgcCdbTerrain.uplugin", "$here\plugins\OgcCdbTerrain\README.md" $dest
New-Item -ItemType Directory -Force "$third\include\ogccdb\runtime" | Out-Null
Copy-Item "$here\include\ogccdb\runtime\ogccdb_runtime.h" "$third\include\ogccdb\runtime"
$bin = New-Item -ItemType Directory -Force "$third\bin"
Copy-Item $dll $bin

# Names a PE file imports (normal and delay-load import tables).
function Get-Imports([string]$file) {
    $b = [System.IO.File]::ReadAllBytes($file)
    $pe = [BitConverter]::ToInt32($b, 0x3C)
    $sections = [BitConverter]::ToUInt16($b, $pe + 6)
    $optSize = [BitConverter]::ToUInt16($b, $pe + 20)
    $opt = $pe + 24
    $dirs = $opt + $(if ([BitConverter]::ToUInt16($b, $opt) -eq 0x20b) { 112 } else { 96 })
    $sec = $opt + $optSize
    $toOffset = {
        param($rva)
        for ($i = 0; $i -lt $sections; $i++) {
            $s = $sec + 40 * $i
            $va = [BitConverter]::ToUInt32($b, $s + 12); $size = [BitConverter]::ToUInt32($b, $s + 8)
            if ($rva -ge $va -and $rva -lt $va + [Math]::Max($size, [BitConverter]::ToUInt32($b, $s + 16))) {
                return [int]($rva - $va + [BitConverter]::ToUInt32($b, $s + 20))
            }
        }
        return -1
    }
    $names = @()
    foreach ($d in @(@{ Index = 1; Size = 20; Name = 12 }, @{ Index = 13; Size = 32; Name = 4 })) {
        $rva = [BitConverter]::ToUInt32($b, $dirs + 8 * $d.Index)
        if ($rva -eq 0) { continue }
        $at = & $toOffset $rva
        while ($at -ge 0 -and $at + $d.Size -le $b.Length) {
            $nameRva = [BitConverter]::ToUInt32($b, $at + $d.Name)
            if ($nameRva -eq 0) { break }
            $n = & $toOffset $nameRva
            $end = [Array]::IndexOf($b, [byte]0, $n)
            $names += [System.Text.Encoding]::ASCII.GetString($b, $n, $end - $n)
            $at += $d.Size
        }
    }
    return $names
}

$searchDirs = @($bin.FullName) + ($env:PATH -split ";" | Where-Object { $_ -and (Test-Path $_) })
$windir = $env:windir.ToLower()
$done = @{}
$missing = @()
function Add-Dependencies([string]$file) {
    foreach ($name in Get-Imports $file) {
        $key = $name.ToLower()
        if ($done.ContainsKey($key) -or $key -like "api-ms-*" -or $key -like "ext-ms-*") { continue }
        $done[$key] = $true
        $path = $null
        foreach ($d in $searchDirs) { if (Test-Path "$d\$name") { $path = "$d\$name"; break } }
        if (-not $path) {
            if (-not (Test-Path "$env:windir\System32\$name")) { $script:missing += $name }
            continue
        }
        if ($path.ToLower().StartsWith($windir)) { continue }  # part of Windows
        if (-not (Test-Path "$bin\$name")) { Copy-Item $path $bin }
        Add-Dependencies "$bin\$name"
    }
}
Add-Dependencies "$bin\ogccdb_runtime_c.dll"

# GDAL format drivers that are plugins (JPEG 2000 imagery): loaded at run time, not imported.
$plugins = $null
if ($env:GDAL_DRIVER_PATH) { $plugins = $env:GDAL_DRIVER_PATH -split ";" | Where-Object { Test-Path $_ } | Select-Object -First 1 }
if (-not $plugins -and (Test-Path "$deps\lib\gdalplugins")) { $plugins = "$deps\lib\gdalplugins" }
if ($plugins) {
    $pdir = New-Item -ItemType Directory -Force "$bin\gdalplugins"
    foreach ($p in Get-ChildItem "$plugins\*.dll") {
        Copy-Item $p.FullName $pdir
        Add-Dependencies $p.FullName
    }
    Write-Host "GDAL plugins: $((Get-ChildItem "$pdir\*.dll").Name -join ', ')"
} else {
    Write-Warning "no GDAL plugin folder found: JPEG 2000 imagery will not load"
}

# PROJ's database and GDAL's data files. The plugin points PROJ_DATA and GDAL_DATA
# (as GDAL options) at these, so PROJ_LIB / GDAL_DATA of other installations in the
# environment are not used; without the plugin, PROJ also finds ..\share\proj next
# to its own DLL.
if (Test-Path "$third\share") { Remove-Item -Recurse -Force "$third\share" }
New-Item -ItemType Directory -Force "$third\share" | Out-Null
if (Test-Path "$deps\share\proj\proj.db") {
    Copy-Item -Recurse "$deps\share\proj" "$third\share\proj"
} else {
    Write-Warning "no proj.db in $deps\share\proj: coordinate transformations will fail"
}
if (Test-Path "$deps\share\gdal") { Copy-Item -Recurse "$deps\share\gdal" "$third\share\gdal" }
if ($missing) { Write-Warning "DLLs not found: $($missing -join ', ')" }
Write-Host "DLLs next to the runtime: $((Get-ChildItem "$bin\*.dll").Count)"

Write-Host ""
Write-Host "Done. The plugin is in $dest."
Write-Host "Next: build the project's editor target, then place a 'CDB Terrain' actor and set its CDB Path."
