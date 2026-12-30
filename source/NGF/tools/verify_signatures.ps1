# Checks the Authenticode signatures of our three programs with Windows itself.
#   verify_signatures.ps1 -Dir <signed files> -Policy test-signing|release-signing
# release-signing: every signature must be Valid (trusted, unchanged) and time-stamped.
# test-signing: the test certificate is not trusted by Windows, so an untrusted root is accepted. A changed or unsigned file is not.
# Both: a copy with one changed byte must be reported as HashMismatch; this shows that the check works.
param([Parameter(Mandatory = $true)][string]$Dir, [Parameter(Mandatory = $true)][ValidateSet('test-signing', 'release-signing')][string]$Policy)
$ErrorActionPreference = 'Stop'
$bad = 0; $thumbs = @(); $rows = @()
$tmp = Join-Path ([IO.Path]::GetTempPath()) ('udsig_' + [Guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $tmp | Out-Null
foreach ($n in 'UntilDawn.exe', 'UntilDawnLauncher.exe', 'UDLanguageImporter.exe') {
    $p = Join-Path $Dir $n
    $s = Get-AuthenticodeSignature -LiteralPath $p
    $c = $s.SignerCertificate
    $ts = [bool]$s.TimeStamperCertificate
    $chain = ''
    if ($c) {
        $thumbs += $c.Thumbprint
        $x = New-Object System.Security.Cryptography.X509Certificates.X509Chain
        $x.ChainPolicy.RevocationMode = 'NoCheck'
        [void]$x.Build($c)
        $chain = (@($x.ChainStatus | ForEach-Object { $_.Status }) -join ',')
    }
    if ($Policy -eq 'release-signing') { $ok = ($s.Status -eq 'Valid') -and $ts }
    else {
        $trustOnly = @($chain -split ',' | Where-Object { $_ -and $_ -notin 'UntrustedRoot', 'PartialChain' }).Count -eq 0
        $ok = [bool]$c -and ($s.Status -eq 'Valid' -or ($s.Status -in 'UnknownError', 'NotTrusted' -and $chain -and $trustOnly))
    }
    # the control: change one byte of the program's code in a copy
    $b = [IO.File]::ReadAllBytes($p); $b[0x1000] = $b[0x1000] -bxor 1
    $t = Join-Path $tmp $n; [IO.File]::WriteAllBytes($t, $b)
    $control = (Get-AuthenticodeSignature -LiteralPath $t).Status
    if ($control -ne 'HashMismatch') { $ok = $false }
    if (-not $ok) { $bad++ }
    $rows += [pscustomobject]@{ File = $n; Pass = $ok; Status = $s.Status; Chain = $chain; TimeStamped = $ts; ChangedCopy = $control; Signer = $(if ($c) { $c.Subject }); Issuer = $(if ($c) { $c.Issuer }); Thumbprint = $(if ($c) { $c.Thumbprint }) }
    Write-Host "$n : $($s.StatusMessage)"
}
$rows | Format-List | Out-String | Write-Host
if ($env:GITHUB_STEP_SUMMARY) {
    $m = @("## Signature check ($Policy)", '', '| File | Result | Windows status | Chain | Time stamp | Changed copy | Signer |', '|---|---|---|---|---|---|---|')
    foreach ($r in $rows) { $m += "| $($r.File) | $(if ($r.Pass) { 'pass' } else { 'FAIL' }) | $($r.Status) | $($r.Chain) | $($r.TimeStamped) | $($r.ChangedCopy) | $($r.Signer) |" }
    Add-Content -LiteralPath $env:GITHUB_STEP_SUMMARY -Value $m -Encoding utf8
}
if ($thumbs.Count -ne 3 -or @($thumbs | Select-Object -Unique).Count -ne 1) { Write-Host 'the three programs are not signed with one and the same certificate'; $bad++ }
if ($bad) { Write-Host 'SIGNATURE CHECK FAILED'; exit 1 }
Write-Host "signature check passed ($Policy)"
exit 0
