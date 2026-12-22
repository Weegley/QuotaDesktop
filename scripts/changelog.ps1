function Get-QuotaChangelog {
    param([string]$Text, [version]$Version, [string]$SourceNotes)
    if ($Version.Revision -lt 0) { throw 'Expected a four-part application version' }
    $base = $Version.ToString(3)
    $text = $Text.Replace([string][char]13, '')
    $headers = [regex]::Matches($text, '(?m)^#{2,6}[ \t]+.*$')
    foreach ($heading in $headers) {
        if ($heading.Value.TrimEnd() -cnotmatch "^## v\d+\.\d+\.\d+(\.\d+)?$|^### (What's new|Что нового)$") { throw "Unexpected changelog heading: $($heading.Value)" }
    }
    $pattern = '(?ms)^## v(?<version>\d+\.\d+\.\d+(?:\.\d+)?)[ \t]*\n(?<body>.*?)(?=^## |\z)'
    $sections = @([regex]::Matches($text, $pattern))
    $pending = @($sections | Where-Object { $_.Groups['version'].Value -ceq $base })
    if ($pending.Count -gt 1) { throw "Duplicate pending section for v$base" }
    if (!$SourceNotes) {
        if ($pending.Count -ne 1) { throw "Expected exactly one section for v$base" }
        $body = $pending[0].Groups['body'].Value.Trim()
    } else {
        $source = $SourceNotes.Replace([string][char]13, '')
        $prefix = "## v$Version`n`n"
        if (!$source.StartsWith($prefix)) { throw 'Invalid source notes version' }
        $body = $source.Substring($prefix.Length).Trim()
    }
    if ($body -cnotmatch "(?ms)\A### What's new\n(?<en>.*?)^### Что нового\n(?<ru>.*)\z" -or !$Matches.en.Trim() -or !$Matches.ru.Trim() -or [regex]::Matches($body, '(?m)^### ').Count -ne 2) { throw "Missing or duplicate English/Russian release notes for v$base" }
    $notes = "## v$Version`n`n$body`n"
    $frozen = "## v$Version`n`n> [v$Version](https://github.com/Weegley/QuotaDesktop/releases/tag/v$Version)`n`n$body`n"
    $existing = @($sections | Where-Object { $_.Groups['version'].Value -ceq "$Version" })
    if ($existing.Count -gt 1) { throw "Duplicate published section for v$Version" }
    if ($existing.Count) {
        if ($existing[0].Value.Trim() -cne $frozen.Trim()) { throw "Published section for v$Version differs from tested notes" }
        return [pscustomobject]@{ Notes = $notes; Changelog = $text }
    }
    if ($pending.Count -and $pending[0].Groups['body'].Value.Trim() -ceq $body) {
        $s = $pending[0]
        $text = $text.Remove($s.Index, $s.Length)
    }
    $sections = @([regex]::Matches($text, $pattern))
    $insert = $text.Length
    foreach ($s in $sections) {
        $v = [version]$s.Groups['version'].Value
        if ($v.Revision -ge 0 -and $v -lt $Version) { $insert = $s.Index; break }
        if ($v.Revision -lt 0 -and $v.ToString(3) -ne $base -and $v -lt [version]$base) { $insert = $s.Index; break }
    }
    $before = $text.Substring(0, $insert)
    $after = $text.Substring($insert)
    if ($before -and !$before.EndsWith("`n`n")) { $before = $before.TrimEnd("`n") + "`n`n" }
    if ($after) { $frozen += "`n" }
    [pscustomobject]@{ Notes = $notes; Changelog = $before + $frozen + $after }
}
