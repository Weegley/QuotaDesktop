param([Parameter(Mandatory)][string]$Fixture)
$ErrorActionPreference = 'Stop'
$dir = Join-Path ([IO.Path]::GetTempPath()) ("Quota watch " + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $dir | Out-Null
try {
    $exe = Join-Path $dir 'fixture.exe'
    $result = Join-Path $dir 'recovery.txt'
    Copy-Item -LiteralPath $Fixture -Destination $exe
    foreach ($mode in 'normal', 'stop', 'crash') {
        $p = Start-Process -FilePath $exe -WindowStyle Hidden -ArgumentList '--test-watch',$mode -PassThru
        if (!$p.WaitForExit(8000) -or $p.ExitCode -ne $(if ($mode -eq 'normal') {0} else {-1073741819})) {
            throw "Fixture failed in $mode"
        }
        $limit = [datetime]::UtcNow.AddSeconds(12)
        while (Get-Process -Name fixture -ErrorAction SilentlyContinue | Where-Object Path -EQ $exe) {
            if ([datetime]::UtcNow -ge $limit) { throw "Watch timeout in $mode" }
            Start-Sleep -Milliseconds 100
        }
        if ($mode -ne 'crash' -and (Test-Path -LiteralPath $result)) {throw "Unexpected restart in $mode"}
    }
    if ((Get-Content -Raw -LiteralPath $result).Trim() -ne 'recovered') {throw 'Expected one restart'}
} finally {
    Remove-Item -LiteralPath $dir -Recurse -Force
}
