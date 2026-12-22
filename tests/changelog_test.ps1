$ErrorActionPreference = 'Stop'
. "$PSScriptRoot/../scripts/changelog.ps1"
$source = "## v1.2.3`n`n### What's new`n`n- One`n`n### Что нового`n`n- Один`n"
$first = Get-QuotaChangelog $source '1.2.3.9'
if (!$first.Notes.StartsWith('## v1.2.3.9') -or !$first.Changelog.Contains('> [v1.2.3.9]')) { throw 'First release failed' }
$new = $source.Replace('- One','- Two').Replace('- Один','- Два') + "`n" + $first.Changelog
$second = Get-QuotaChangelog $new '1.2.3.11'
if ($second.Changelog.IndexOf('## v1.2.3.11') -ge $second.Changelog.IndexOf('## v1.2.3.9')) { throw 'Order failed' }
$retry = Get-QuotaChangelog $second.Changelog '1.2.3.9' $first.Notes
if ($retry.Changelog -cne $second.Changelog) { throw 'Retry failed' }
$preserved = Get-QuotaChangelog $new '1.2.3.10' ($first.Notes.Replace('v1.2.3.9','v1.2.3.10'))
if (!$preserved.Changelog.Contains('- Two') -or !$preserved.Changelog.Contains('## v1.2.3.10')) { throw 'New pending notes lost' }
try { Get-QuotaChangelog $second.Changelog.Replace('- One','- Changed') '1.2.3.9' $first.Notes; throw 'Conflict accepted' } catch { if ($_.Exception.Message -eq 'Conflict accepted') { throw } }
Write-Host 'Release sections, ordering, retries and pending preservation passed'
foreach ($invalid in @($source.Replace('## v1.2.3','## v1.2.4'), $source.Replace('### Что нового','### Website'),
                         $source.Replace('- Один',''), ($source + $source))) {
    $rejected = $false
    try { $null = Get-QuotaChangelog $invalid '1.2.3.9' } catch { $rejected = $true }
    if (!$rejected) { throw 'Invalid notes accepted' }
}
if ($second.Notes.Contains('- One') -or $second.Notes.Contains('https:') -or
    !$second.Notes.Contains('- Два') -or !$second.Notes.Contains('- Two')) {throw 'Wrong build notes'}
