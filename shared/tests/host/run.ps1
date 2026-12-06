# Builds and runs the host test of the portable core against the simulated Gen4.
# Compiler: Zig's clang (pip install ziglang), or set $env:CC to any C99 compiler.
$ErrorActionPreference = "Stop"
$root = Resolve-Path "$PSScriptRoot\..\.."
$out  = Join-Path $env:TEMP "gen4_sim_test.exe"
$src  = @("$root\tests\host\sim_test.c") + (Get-ChildItem "$root\components\gen4core\*.c" | ForEach-Object FullName)
$flags = @("-std=c99", "-O1", "-g", "-Wall", "-Wextra", "-Wpedantic", "-Werror", "-Wno-unused-parameter",
           "-fsanitize=undefined", "-fno-sanitize-trap=undefined", "-I$root\components\gen4core\include", "-o", $out)

if ($env:CC) {
    & $env:CC @flags @src
} else {
    $zigpy = Join-Path $env:USERPROFILE ".venvs\hostcc\Scripts\python.exe"
    & $zigpy -m ziglang cc @flags @src
}
if ($LASTEXITCODE -ne 0) { throw "compile failed" }
& $out
exit $LASTEXITCODE
