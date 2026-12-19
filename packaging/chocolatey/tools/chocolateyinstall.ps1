$ErrorActionPreference = 'Stop'
$toolsDir = Split-Path -Parent $MyInvocation.MyCommand.Definition
$packageArgs = @{
  packageName    = 'nife'
  url64bit       = 'https://github.com/DauphinDM/nife/releases/download/v0.5.0/nife-0.5.0-windows-x64.zip'
  checksum64     = 'fb6ce747956edfc73c4e6425953b063fc851ed9bcf1f44ff73264db6e8955f95'
  checksumType64 = 'sha256'
  unzipLocation  = $toolsDir
}
Install-ChocolateyZipPackage @packageArgs
Install-BinFile -Name 'nifec' -Path (Join-Path $toolsDir 'bin\nifec.exe')
