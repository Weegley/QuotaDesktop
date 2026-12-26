param([string]$Old, [string]$Next)
$ErrorActionPreference = 'Stop'
$expected = (Get-FileHash -LiteralPath $Next).Hash
foreach ($mode in 'full log general', 'compact log') {
    $dir = Join-Path $PSScriptRoot "../build/gui-test-$($mode.Split(' ')[0])"
    $null = New-Item -ItemType Directory -Force -Path $dir
    $dir = (Resolve-Path -LiteralPath $dir).Path
    $target = Join-Path $dir 'Quota Desktop.exe'
    $archive = Join-Path $dir 'fixture.zip'
    $marker = Join-Path $dir 'restored.txt'
    $env:TEMP = $env:TMP = $dir
    Copy-Item -LiteralPath $Old -Destination $target -Force
    Set-Content -LiteralPath $marker -Value 'waiting'
    $zipInput = Join-Path $dir 'package'
    $null = New-Item -ItemType Directory -Force -Path $zipInput
    Copy-Item -LiteralPath $Next -Destination (Join-Path $zipInput 'Quota Desktop.exe') -Force
    Compress-Archive -LiteralPath (Join-Path $zipInput 'Quota Desktop.exe') -DestinationPath $archive -Force
    $asset = @{
        name = 'QuotaDesktop-Windows-x64.zip'
        size = (Get-Item $archive).Length
        browser_download_url = 'https://github.com/Weegley/QuotaDesktop/releases/download/v1.0.0.13/QuotaDesktop-Windows-x64.zip'
        digest = 'sha256:' + (Get-FileHash -LiteralPath $archive).Hash.ToLowerInvariant()
    }
    $latest = @{tag_name='v1.0.0.13'; body="- First`n- Middle`n- Latest"; assets=@($asset)}
    $history = @(
        @{tag_name='v1.0.0.12'; body='- Middle'}
        @{tag_name='v1.0.0.10'; body='- Installed'}
        @{tag_name='v1.0.0.11'; body='- First'}
    )
    $latest.body = "### What's new`n$($latest.body)`n### Что нового`n- Первое`n- Второе`n- Новое"
    $history[0].body = "### What's new`n- Middle`n### Что нового`n- Второе"
    $history[2].body = "### What's new`n- First`n### Что нового`n- Первое"
    $latest | ConvertTo-Json -Depth 5 | Set-Content (Join-Path $dir 'latest.json') -Encoding utf8NoBOM
    if ($mode -eq 'full log general') {
        # Prove the tagged file contributes entries missing from the list.
        $history[1].body = "### What's new`n- Installed`n### Что нового`n- Уже установлено"
        $entries = foreach ($release in $history) {
            "## $($release.tag_name)`n`n$($release.body)`n"
        }
        $entries | Set-Content (Join-Path $dir 'history.md') -Encoding utf8NoBOM
        '[]' | Set-Content (Join-Path $dir 'history.json') -Encoding utf8NoBOM
    } else {
        # No usable changelog: exercise pagination through release metadata.
        '' | Set-Content (Join-Path $dir 'history.md') -Encoding utf8NoBOM
        $history | ConvertTo-Json | Set-Content (Join-Path $dir 'history.json') -Encoding utf8NoBOM
    }
    if ($mode -eq 'compact log') { Set-Content (Join-Path $dir 'compact.test') 'compact' }
    $process = Start-Process -FilePath $target -ArgumentList '--test-upgrade' -WindowStyle Hidden -WorkingDirectory $dir -PassThru
    if (!$process.WaitForExit(20000) -or $process.ExitCode -ne 0) {
        throw "Old GUI failed ($mode), exit $($process.ExitCode), $dir"
    }
    $until = [datetime]::UtcNow.AddSeconds(18)
    do {
        Start-Sleep -Milliseconds 150
        $running = Get-Process -Name 'Quota Desktop' -ErrorAction SilentlyContinue | Where-Object Path -EQ $target
    } while (($running -or (Get-Content $marker -Raw) -ne "1.0.0.13 $mode") -and [datetime]::UtcNow -lt $until)
    if ($running -or (Get-Content $marker -Raw) -ne "1.0.0.13 $mode" -or
        (Get-FileHash -LiteralPath $target).Hash -ne $expected) { throw "Restart failed ($mode), $dir" }
    $saved = Get-Content (Join-Path $dir 'fixture-settings.json') -Raw | ConvertFrom-Json
    if ($saved.resumeVersion -or $saved.resumeTab -ne -1 -or $saved.resumeSettings -ne -1) {throw 'State replay risk'}
    if (Get-ChildItem -LiteralPath $dir -Force | Where-Object Name -Match 'QuotaDesktop-update-|\.old$') {throw 'Incomplete cleanup'}
    $files = Get-ChildItem -LiteralPath (Join-Path $dir 'TrafficLogs') -Filter 'traffic-*.csv' | Sort-Object Name
    $samples = @($files | ForEach-Object { Import-Csv -LiteralPath $_.FullName -Delimiter ';' } |
        Where-Object Event -eq 'Sample')
    if ($mode -eq 'compact log') {
        if ($samples.Count -ne 2 -or $samples[0].TotalDeltaBytes -or $samples[1].TotalDeltaBytes -ne '2618038' -or
            $samples[1].QuotaDeltaMB -ne '3' -or $samples[1].DifferenceMB -ne '0.381962' -or
            $samples[1].Notes -ne 'resumed after restart') { throw 'Traffic continuity failed during upgrade' }
    } elseif ($samples.Count -ne 3 -or $samples[1].QuotaDeltaMB -ne '3' -or $samples[1].TotalDeltaBytes -or
              $samples[1].DifferenceMB -or $samples[1].Notes -notlike 'quota resumed after restart*' -or
              $samples[2].QuotaDeltaMB -ne '11.2' -or $samples[2].TotalDeltaBytes -ne '7558611' -or
              $samples[2].DifferenceMB -ne '3.641389') {
        throw 'Lost or duplicated traffic after simulated reboot'
    }
    Write-Host "PASS 1.0.0.10 -> 1.0.0.13 | 3 release sections | $mode | one-shot restore and cleanup"
}
