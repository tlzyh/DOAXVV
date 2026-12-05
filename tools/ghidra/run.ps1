# Run a script from tools\ghidra on the analyzed DOAX_VV.exe (read-only project).
#   powershell -File tools\ghidra\run.ps1 DumpRefs.java out\ghidra\dump 1 fn:141234560
# Ghidra lives in $env:GHIDRA_HOME (default D:\Tools\ghidra_12.2); log in out\ghidra\run.log.
param([Parameter(Mandatory = $true)][string]$Script, [Parameter(ValueFromRemainingArguments = $true)][string[]]$ScriptArgs)

$repo = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$ghidra = if ($env:GHIDRA_HOME) { $env:GHIDRA_HOME } else { 'D:\Tools\ghidra_12.2' }
$proj = Join-Path $repo 'out\ghidra'
if (-not $env:GHIDRA_HEADLESS_MAXMEM) { $env:GHIDRA_HEADLESS_MAXMEM = '16G' }
$resolved = foreach ($a in $ScriptArgs) {
    if ($a -match '^(out|tools)\\') { Join-Path $repo $a } else { $a }
}
'n' | & "$ghidra\support\analyzeHeadless.bat" $proj doaxvv -process DOAX_VV.exe -noanalysis -readOnly `
    -scriptPath $PSScriptRoot -postScript $Script @resolved *> (Join-Path $proj 'run.log')
Select-String (Join-Path $proj 'run.log') -Pattern "$Script>|ERROR|Exception" | ForEach-Object { $_.Line }
