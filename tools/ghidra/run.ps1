# Run a script from tools\ghidra on the analyzed DOAX_VV.exe (read-only project).
#   powershell -File tools\ghidra\run.ps1 DumpRefs.java out\ghidra\dump 1 fn:141234560
# Ghidra is $env:GHIDRA_HOME or programs.ghidra of paths.ini; the project and run.log are in <out>\ghidra.
param([Parameter(Mandatory = $true)][string]$Script, [Parameter(ValueFromRemainingArguments = $true)][string[]]$ScriptArgs)

$repo = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)

function Get-RepoPath([string]$Section, [string]$Key) {
    $value = $null
    foreach ($file in 'paths.ini', 'paths.local.ini') {
        $path = Join-Path $repo $file
        if (-not (Test-Path $path)) { continue }
        $current = ''
        foreach ($line in Get-Content $path -Encoding UTF8) {
            if ($line -match '^\s*\[(.+)\]\s*$') { $current = $Matches[1] }
            elseif ($current -eq $Section -and $line -match '^\s*([^;#=\s][^=]*?)\s*=\s*(.*?)\s*$' -and $Matches[1] -eq $Key) { $value = $Matches[2] }
        }
    }
    $value = [Environment]::ExpandEnvironmentVariables($value)
    if ([IO.Path]::IsPathRooted($value)) { $value } else { Join-Path $repo $value }
}

$ghidra = if ($env:GHIDRA_HOME) { $env:GHIDRA_HOME } else { Get-RepoPath 'programs' 'ghidra' }
$out = Get-RepoPath 'paths' 'out'
$proj = Join-Path $out 'ghidra'
if (-not $env:GHIDRA_HEADLESS_MAXMEM) { $env:GHIDRA_HEADLESS_MAXMEM = '16G' }
$resolved = @(foreach ($a in $ScriptArgs) {
    if ($a -match '^out\\(.*)$') { Join-Path $out $Matches[1] }
    elseif ($a -match '^tools\\') { Join-Path $repo $a }
    else { $a }
})
'n' | & "$ghidra\support\analyzeHeadless.bat" $proj doaxvv -process DOAX_VV.exe -noanalysis -readOnly `
    -scriptPath $PSScriptRoot -postScript $Script @resolved *> (Join-Path $proj 'run.log')
Select-String (Join-Path $proj 'run.log') -Pattern "$Script>|ERROR|Exception" | ForEach-Object { $_.Line }
