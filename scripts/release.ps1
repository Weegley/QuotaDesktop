# Run only in the release job, using the tested commit and its verified artifact.
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot/changelog.ps1"
$repo = $env:GITHUB_REPOSITORY
$version = [version]$env:QUOTA_VERSION
$tag = "v$version"
$zip = 'dist/QuotaDesktop-Windows-x64.zip'
if ($repo -cne 'Weegley/QuotaDesktop' -or $env:GITHUB_REF -ne 'refs/heads/main' -or
    $version.Revision -ne [int]$env:GITHUB_RUN_NUMBER -or (git rev-parse HEAD) -ne $env:GITHUB_SHA) {
    throw 'Unexpected release context'
}
if ((Get-FileHash -LiteralPath $zip -Algorithm SHA256).Hash -ne $env:QUOTA_SHA256) {
    throw 'The release ZIP differs from the tested build'
}
$notes = (Get-QuotaChangelog (Get-Content CHANGELOG.md -Raw -Encoding utf8) $version).Notes
$notesFile = Join-Path $env:RUNNER_TEMP 'quota-release-notes.md'
[IO.File]::WriteAllText($notesFile, $notes)

function Get-ReleaseTagCommit {
    $refs = @(git ls-remote --tags origin "refs/tags/$tag" "refs/tags/$tag^{}")
    if ($LASTEXITCODE) { throw 'Cannot verify remote tag' }
    if ($refs.Count) { return ($refs[-1] -split '\s+')[0] }
}
$existing = Get-ReleaseTagCommit
if (!$existing) {
    git push origin "$($env:GITHUB_SHA):refs/tags/$tag"
    if ($LASTEXITCODE) { throw "Cannot create $tag" }
}
if ((Get-ReleaseTagCommit) -ne $env:GITHUB_SHA) { throw "$tag belongs to another commit" }

# A rerun may be retrying just the changelog write. Never replace a published asset.
$releaseApi = "repos/$repo/releases/tags/$tag"
$published = gh api $releaseApi 2>$null
if ($LASTEXITCODE) {
    # An older workflow may be retried after a newer release went live.
    $latest = gh api "repos/$repo/releases/latest" --jq '.tag_name'
    if ($LASTEXITCODE -or $latest -cnotmatch '^v\d+\.\d+\.\d+\.\d+$') { throw 'Cannot verify latest version' }
    $markLatest = if ($version -gt [version]$latest.Substring(1)) { '--latest' } else { '--latest=false' }
    gh release create $tag $zip --repo $repo --verify-tag $markLatest --title "Quota Desktop $tag" --notes-file $notesFile
    if ($LASTEXITCODE) { throw 'Release publication failed' }
    $published = gh api $releaseApi
    if ($LASTEXITCODE) { throw 'Could not confirm published release' }
}
$release = $published | ConvertFrom-Json
$assets = @($release.assets | Where-Object name -CEQ 'QuotaDesktop-Windows-x64.zip')
if ($release.draft -or $release.prerelease -or $assets.Count -ne 1 -or
    $assets[0].state -ne 'uploaded' -or $assets[0].digest -notmatch '^sha256:[a-f0-9]{64}$') {
    throw 'Missing or incomplete stable release'
}
if ($assets[0].digest -ne "sha256:$env:QUOTA_SHA256") { throw 'Published ZIP digest mismatch' }

# Update only CHANGELOG.md on current main. The file SHA protects concurrent edits.
$endpoint = "repos/$repo/contents/CHANGELOG.md"
for ($attempt = 1; $attempt -le 3; $attempt++) {
    $raw = gh api "$($endpoint)?ref=main"
    if ($LASTEXITCODE) { throw 'Cannot read the current changelog' }
    $file = $raw | ConvertFrom-Json
    $text = [Text.Encoding]::UTF8.GetString([Convert]::FromBase64String($file.content))
    $updated = (Get-QuotaChangelog $text $version $notes).Changelog
    if ($updated -ceq $text) { return }
    $body = @{
        message = "Record $tag in CHANGELOG.md [skip ci]"
        content = [Convert]::ToBase64String([Text.Encoding]::UTF8.GetBytes($updated))
        branch = 'main'
        sha = $file.sha
    } | ConvertTo-Json -Compress
    $body | gh api --method PUT $endpoint --input - --silent
    if (!$LASTEXITCODE) { return }
    Start-Sleep -Seconds 2
}
throw "Published $tag, but could not update CHANGELOG.md"
