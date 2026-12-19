param([Parameter(Mandatory)][string]$FontPath,
      [string]$CopyPath = (Join-Path $PSScriptRoot '../reference/Copy.hpp'))
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName PresentationCore
$face = [System.Windows.Media.GlyphTypeface]::new([Uri]::new((Resolve-Path -LiteralPath $FontPath).Path))
$source = [IO.File]::ReadAllText((Resolve-Path -LiteralPath $CopyPath).Path, [Text.Encoding]::UTF8)
$matchesFound = [regex]::Matches($source,'\{ Key::\w+, "([^"]+)", "([^"]+)" \}')
if ($matchesFound.Count -eq 0) { throw 'No text pairs' }
$chars = foreach ($row in $matchesFound) {
  foreach ($i in 1,2) { $row.Groups[$i].Value.ToCharArray() }
}
$unique = $chars | ForEach-Object { [int]$_ } | Sort-Object -Unique
$missing = @($unique | Where-Object { !$face.CharacterToGlyphMap.ContainsKey($_) -or $face.CharacterToGlyphMap[$_] -eq 0 })
$face.FamilyNames.Values
Write-Output ("Pairs={0} Characters={1} Missing={2}" -f $matchesFound.Count,$unique.Count,$missing.Count)
if ($missing.Count -gt 0) { throw ($missing -join ',') }
