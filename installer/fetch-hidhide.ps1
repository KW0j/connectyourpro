$ErrorActionPreference = 'Stop'
$name = 'HidHide_1.5.230_x64.exe'
$hash = 'F4BBBCB82E6258641B887C74BC81C4C5F66E4AA811808DFC304347687B7605F6'
$dir = Join-Path $PSScriptRoot 'redist'
[void][IO.Directory]::CreateDirectory($dir)
$temp = Join-Path $dir (([guid]::NewGuid()).ToString() + '.exe')
try {
    Invoke-WebRequest "https://github.com/nefarius/HidHide/releases/download/v1.5.230.0/$name" -UseBasicParsing -OutFile $temp
    if ((Get-FileHash -LiteralPath $temp).Hash -ne $hash) { throw 'HidHide package checksum mismatch.' }
    if ((Get-AuthenticodeSignature -LiteralPath $temp).Status -ne 'Valid') { throw 'HidHide signature validation failed.' }
    Move-Item -LiteralPath $temp -Destination (Join-Path $dir $name) -Force
} finally {
    if (Test-Path -LiteralPath $temp) { Remove-Item -LiteralPath $temp }
}
