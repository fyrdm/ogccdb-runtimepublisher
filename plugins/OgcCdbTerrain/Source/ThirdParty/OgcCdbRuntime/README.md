Filled by `scripts/stage-engine-plugin.sh` (Linux) or `scripts\stage-engine-plugin.ps1`
(Windows): `include/` (the runtime's C header) and `lib/libogccdb_runtime_c.so`, or on
Windows `bin/` (`ogccdb_runtime_c.dll`, the DLLs it loads, `gdalplugins/`) and
`share/` (`proj`: PROJ's database, `gdal`: GDAL's data files). Not kept in git.
