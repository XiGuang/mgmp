# Publisher only. Use a dedicated non-exportable current-user signing key.
[CmdletBinding(DefaultParameterSetName='Sign')]
param(
    [Parameter(Mandatory, ParameterSetName='Create')][switch]$Create,
    [Parameter(Mandatory, ParameterSetName='Sign')][switch]$Sign
)
$ErrorActionPreference = 'Stop'
$keyName = 'mgmp-p57-lab-signing-v1'
if ($Create) {
    if ([System.Security.Cryptography.CngKey]::Exists($keyName)) { throw 'Test key already exists' }
    $options = [System.Security.Cryptography.CngKeyCreationParameters]::new()
    $options.ExportPolicy = [System.Security.Cryptography.CngExportPolicies]::None
    $options.KeyUsage = [System.Security.Cryptography.CngKeyUsages]::Signing
    $key = [System.Security.Cryptography.CngKey]::Create(
        [System.Security.Cryptography.CngAlgorithm]::ECDsaP256, $keyName, $options)
} else {
    $key = [System.Security.Cryptography.CngKey]::Open($keyName)
}
try {
    if ($key.ExportPolicy -ne [System.Security.Cryptography.CngExportPolicies]::None) {
        throw 'Unexpected export policy'
    }
    $public = $key.Export([System.Security.Cryptography.CngKeyBlobFormat]::EccPublicBlob)
    if ($public.Length -ne 72) { throw 'Not a P-256 public key' }
    $point = [Convert]::ToHexString($public, 8, 64).ToLowerInvariant()
    if ($Create) { Write-Output $point; return }
    $header = Get-Content -Raw -LiteralPath (Join-Path $PSScriptRoot '../mgmp_station_key.h')
    if (-not $header.Contains('"' + $point + '"')) { throw 'Wrong station key' }
    $payload = [Console]::In.ReadToEnd()
    $doc = $payload | ConvertFrom-Json
    if ($doc.channel -cne 'XiGuang/mgmp/test/p57-live-inspect/station-v1' -or $doc.tag -cne 'P57-R1' -or
        $doc.format -ne 1 -or $doc.commit -cnotmatch '^[a-f0-9]{40}$' -or $doc.serial -lt 1) {
        throw 'Wrong channel or missing station metadata'
    }
    $ecdsa = [System.Security.Cryptography.ECDsaCng]::new($key)
    try {
        $signature = $ecdsa.SignData([System.Text.Encoding]::UTF8.GetBytes($payload),
            [System.Security.Cryptography.HashAlgorithmName]::SHA256)
        if ($signature.Length -ne 64) { throw 'Unexpected signature format' }
        Write-Output ([Convert]::ToHexString($signature).ToLowerInvariant())
    } finally {
        $ecdsa.Dispose()
    }
} finally {
    $key.Dispose()
}
