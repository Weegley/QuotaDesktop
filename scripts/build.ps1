[CmdletBinding()]
param([ValidateRange(0,65535)][int]$Revision=0,[switch]$Test,[switch]$Package,[switch]$DepsOnly,[int]$Jobs=8)
$ErrorActionPreference='Stop'
Set-Location -LiteralPath (Split-Path $PSScriptRoot -Parent)
function Invoke-Checked([string]$exe,[string[]]$params) {
    & $exe @params
    if ($LASTEXITCODE) {throw "$exe returned $LASTEXITCODE"}
}
function Get-PinnedFile($file,$source,$sha) {
    if (!(Test-Path -LiteralPath $file)) {
        Invoke-Checked curl.exe @('-fsSL','--retry','2','-o',"$file.part",$source)
        if ((Get-FileHash -LiteralPath "$file.part").Hash -ne $sha) { throw "Download hash mismatch for $file" }
        Move-Item -LiteralPath "$file.part" -Destination $file
    }
    if ((Get-FileHash -LiteralPath $file).Hash -ne $sha) {throw "Wrong SHA256 for $file"}
}
$vs=& "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (!$vs) {throw 'Visual Studio C++ x64 is required'}
Import-Module "$vs\Common7\Tools\Microsoft.VisualStudio.DevShell.dll"
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
New-Item -ItemType Directory -Force .deps\nlohmann | Out-Null
Get-PinnedFile .deps\nlohmann\json.hpp 'https://raw.githubusercontent.com/nlohmann/json/v3.12.0/single_include/nlohmann/json.hpp' '5F09D1EEBE9B3557F21DF155869AF13BCDE79B74A0748F82CA946E8CC088AAA0'
Get-PinnedFile .deps\wx.7z 'https://github.com/wxWidgets/wxWidgets/releases/download/v3.2.8.1/wxWidgets-3.2.8.1.7z' '43B0FF8C6EC21761A4E1C0113AD62674365F308D2A135D15BFB93F6F237020A9'
if (!(Test-Path .deps\wx\CMakeLists.txt)) {
    Invoke-Checked 7z.exe @('x','-y','.deps\wx.7z','-o.deps\wx')
}
Invoke-Checked cmake @('-S','.','-B','build','-G','Ninja','-DCMAKE_BUILD_TYPE=Release',"-DBUILD_REVISION=$Revision","-DDEPS_ONLY=$([int]$DepsOnly.IsPresent)",'-DBUILD_TESTING=ON')
$buildArgs=@('--build','build','--parallel',"$Jobs")
if ($DepsOnly) {$buildArgs+=@('--target','wxcore')}
Invoke-Checked cmake $buildArgs
if ($DepsOnly){return}
if ($Test) {Invoke-Checked ctest @('--test-dir','build','--output-on-failure')}
if ($Package) {
    New-Item -Type Directory -Force dist | Out-Null
    Copy-Item 'build\Quota Desktop.exe' 'dist\Quota Desktop.exe' -Force
    Compress-Archive -LiteralPath 'dist\Quota Desktop.exe' -DestinationPath dist\QuotaDesktop-Windows-x64.zip -Force
    Get-FileHash dist\QuotaDesktop-Windows-x64.zip
}
