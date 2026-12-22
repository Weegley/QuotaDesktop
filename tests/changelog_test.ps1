$ErrorActionPreference = 'Stop'
. "$PSScriptRoot/../scripts/changelog.ps1"
$source = @"
## v1.2.3

### What's new

- Current change

### Что нового

- Изменение

## v1.2.2

### What's new

- Previous change

### Что нового

- Предыдущее изменение
"@
$first = Get-QuotaChangelog $source '1.2.3.9'
$next = Get-QuotaChangelog $first.Changelog '1.2.3.11'
$again = Get-QuotaChangelog $next.Changelog '1.2.3.9'
if ($next.Notes -cne $first.Notes -or $next.Notes -match 'Previous|https:|Предыдущее' -or
    !$next.Notes.Contains('Изменение') -or !$next.Notes.Contains('Current change') -or
    $next.Changelog -cne $again.Changelog -or $next.Changelog.IndexOf('[v1.2.3.11]') -ge $next.Changelog.IndexOf('[v1.2.3.9]') -or
    !$next.Changelog.Contains('Предыдущее изменение')) { throw 'Unexpected release notes or history' }
foreach ($invalid in @($source.Replace('## v1.2.3','## v1.2.4'), $source.Replace('### Что нового','### Website'),
                         $source.Replace('- Изменение',''), $source.Replace('## v1.2.2','## v1.2.3'))) {
    $rejected = $false
    try { $null = Get-QuotaChangelog $invalid '1.2.3.9' } catch { $rejected = $true }
    if (!$rejected) { throw 'Invalid notes accepted' }
}
Write-Host 'Release sections, localization, history order and idempotence passed'
