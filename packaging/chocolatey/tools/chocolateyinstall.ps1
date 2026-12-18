$ErrorActionPreference = 'Stop'
$toolsDir = Split-Path -Parent $MyInvocation.MyCommand.Definition
$packageArgs = @{
  packageName   = 'nife'
  url64bit      = 'https://github.com/DauphinDM/nife/releases/download/v0.5.0/nife-0.5.0-windows-x64.zip'
  checksum64    = '39c4f7f5252cbcdababca4fb305da1ae64c702a523df57f8798bbe96c07bb70a'
  checksumType64 = 'sha256'
  unzipLocation = $toolsDir
}
Install-ChocolateyZipPackage @packageArgs
Install-BinFile -Name 'nifec' -Path (Join-Path $toolsDir 'bin\nifec.exe')
