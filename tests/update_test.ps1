param([string]$Old,[string]$Next,[switch]$ViaJunction)
$ErrorActionPreference = 'Stop'
$dir = Join-Path ([IO.Path]::GetTempPath()) ("QuotaDesktop тест " + [guid]::NewGuid().ToString("N"))
$null = New-Item -ItemType Directory -Path $dir
$physical = $dir
if ($ViaJunction) {
    $dir = "$physical-link"
    $null = New-Item -ItemType Junction -Path $dir -Target $physical
}
$target = Join-Path $dir 'Quota Desktop.exe'
$archive = Join-Path $dir 'fixture.zip'
$marker = Join-Path $dir 'restarted.txt'
$before = (Get-FileHash -LiteralPath $Old).Hash
$after = (Get-FileHash -LiteralPath $Next).Hash
try {
    $env:TEMP = $dir
    $env:TMP = $dir
    Copy-Item -LiteralPath $Old -Destination $target
    $zip = [IO.Compression.ZipFile]::Open($archive,'Create')
    try {
        $null = [IO.Compression.ZipFileExtensions]::CreateEntryFromFile($zip,$Next,'Quota Desktop.exe')
    } finally { $zip.Dispose() }
    $digest = (Get-FileHash -LiteralPath $archive).Hash.ToLowerInvariant()
    function Invoke-Fixture([string]$Checksum) {
        $process = Start-Process -WindowStyle Hidden -FilePath $target -ArgumentList '--install-fixture',$Checksum -PassThru
        if (!$process.WaitForExit(25000)) {throw 'Fixture did not finish'}
        return $process.ExitCode
    }
    if ((Invoke-Fixture ('0'*64)) -ne 5 -or (Get-FileHash -LiteralPath $target).Hash -ne $before) {
        throw 'Invalid digest was not rejected safely'
    }
    if ((Invoke-Fixture $digest) -ne 0) {throw 'The test updater did not start'}
    $end = [datetime]::UtcNow.AddSeconds(30)
    while (!(Test-Path -LiteralPath $marker) -and [datetime]::UtcNow -lt $end) {Start-Sleep -Milliseconds 150}
    if ((Get-Content -LiteralPath $marker -Raw) -ne '1.0.0.11' -or (Get-FileHash -LiteralPath $target).Hash -ne $after) {
        throw 'Replacement or restart failed'
    }
    if ((Get-ChildItem -LiteralPath $dir -Force).Count -ne 3) {throw 'Unexpected files left after restart'}
    Write-Host 'Digest rejection, replacement, restart and cleanup passed'
} finally {
    foreach($file in $target,$archive,$marker) {
        if (Test-Path -LiteralPath $file) {
            for($attempt=0;$attempt -lt 15;$attempt++){
                try {Remove-Item -LiteralPath $file -ErrorAction Stop;break}
                catch {Start-Sleep -Milliseconds 150}
            }
        }
    }
    if ($ViaJunction -and (Get-Item -LiteralPath $dir).LinkType -eq 'Junction') {
        Remove-Item -LiteralPath $dir
    }
    if (!(Get-ChildItem -Force -LiteralPath $physical)) {Remove-Item -LiteralPath $physical}
}
