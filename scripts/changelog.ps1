# Keep authored notes separate from the links written by the release workflow.
function Get-QuotaChangelog {
    param([string]$Text, [version]$Version)
    if ($Version.Revision -lt 0) { throw 'Expected a four-part application version' }
    $base = $Version.ToString(3)
    $text = $Text.Replace([string][char]13, '')
    $headers = [regex]::Matches($text, '(?m)^#{2,6}[ \t]+.*$')
    foreach ($heading in $headers) {
        if ($heading.Value.TrimEnd() -cnotmatch "^## v\d+\.\d+\.\d+$|^### (What's new|Что нового)$") {
            throw "Unexpected changelog heading: $($heading.Value)"
        }
    }
    $sections = [regex]::Matches($text, '(?ms)^## v' + [regex]::Escape($base) + '[ \t]*\n(?<body>.*?)(?=^## |\z)')
    if ($sections.Count -ne 1) { throw "Expected exactly one section for v$base" }
    $section = $sections[0]
    $body = $section.Groups['body'].Value.Trim()
    $links = @()
    while ($body.StartsWith('> ')) {
        $line = $body.Split([char]10, 2)[0]
        if ($line -cnotmatch '^> \[v(\d+\.\d+\.\d+\.\d+)\]\(https://github\.com/Weegley/QuotaDesktop/releases/tag/v\1\)$') {
            throw "Invalid release link: $line"
        }
        $published = [version]$Matches[1]
        if ($published.ToString(3) -ne $base) { throw "Misplaced release link: $line" }
        $links += $published
        $body = $body.Substring($line.Length).TrimStart()
    }
    if ($body -cnotmatch "(?ms)\A### What's new\n(?<en>.*?)^### Что нового\n(?<ru>.*)\z" -or
        !$Matches.en.Trim() -or !$Matches.ru.Trim() -or
        [regex]::Matches($body, '(?m)^### ').Count -ne 2) {
        throw "Missing or duplicate English/Russian release notes for v$base"
    }
    $links += $Version
    $lines = foreach ($tag in ($links | Sort-Object -Unique -Descending)) {
        "> [v$tag](https://github.com/Weegley/QuotaDesktop/releases/tag/v$tag)"
    }
    $lf = [char]10
    $start = "## v$base$lf$lf"
    $newSection = $start + ($lines -join $lf) + "$lf$lf" + $body + $lf
    $tail = $text.Substring($section.Index + $section.Length)
    if ($tail) { $newSection += $lf }
    [pscustomobject]@{
        Notes = $start + $body + $lf
        Changelog = $text.Substring(0, $section.Index) + $newSection + $tail
    }
}
