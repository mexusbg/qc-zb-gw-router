# Windows SWD helper. See README.md for wiring and backup steps.
[CmdletBinding()]
param(
    [Parameter(Mandatory, Position = 0)]
    [ValidateSet('wrg1-id', 'wrg1-backup', 'wrg1-flash', 'wrg1-restore',
                 'tyzs3-info', 'tyzs3-backup', 'tyzs3-flash', 'tyzs3-restore')]
    [string]$Action,
    [string]$Out,
    [string]$Image,
    [string]$App,
    [string]$Backup,
    [switch]$ForgetWifi,
    [string]$OpenOcd = $(if ($env:QCGW_OPENOCD) { $env:QCGW_OPENOCD } else { 'openocd' })
)

$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$configs = Join-Path $here 'openocd'

function Get-FullPath([string]$Path) {
    # Relative to the PowerShell location, not the process working directory.
    $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Path)
}

function Convert-TclPath([string]$Path) {
    if ((Get-FullPath $Path) -match '[{}\r\n]') { throw 'Unsupported path' }
    '{' + ((Get-FullPath $Path) -replace '\\', '/') + '}'
}

function Assert-Listed([string]$Path) {
    $full = Get-FullPath $Path
    if (-not (Test-Path -LiteralPath $full)) { throw "$Path does not exist" }
    $sums = Join-Path (Split-Path $full) 'SHA256SUMS'
    $entry = "$(Get-Sha256 $full)  $(Split-Path -Leaf $full)"
    if (-not (Test-Path -LiteralPath $sums) -or $entry -cnotin (Get-Content -LiteralPath $sums)) { throw "Missing or mismatched SHA256SUMS entry for $Path" }
    $full
}

function Write-Slice([byte[]]$Bytes, [int]$Start, [int]$Length, [string]$Path) {
    $slice = New-Object byte[] $Length
    [Array]::Copy($Bytes, $Start, $slice, 0, $Length)
    [IO.File]::WriteAllBytes($Path, $slice)
}

function New-Scratch {
    $folder = Join-Path (Split-Path (Get-FullPath $Backup)) ("qcgw-" + [guid]::NewGuid().ToString('N'))
    (New-Item -ItemType Directory -Path $folder).FullName
}

function Invoke-OpenOcd([string]$Config, [string[]]$Commands) {
    $arguments = @('-s', $configs, '-f', (Join-Path $configs $Config), '-c', 'init')
    # Start the WRG1 RAM flasher before the stock app can enable its watchdog.
    # Halting an already running SDK task led to an external reset mid-read.
    if ($Config -eq 'wrg1.cfg') { $arguments += @('-c', 'reset halt') }
    foreach ($command in $Commands) { $arguments += @('-c', $command) }
    $arguments += @('-c', 'shutdown')
    & $OpenOcd @arguments | Out-Host
    if ($LASTEXITCODE -ne 0) { throw "OpenOCD failed ($($Config): $($Commands -join '; '))" }
}

function Get-Sha256([string]$Path) { (Get-FileHash -Algorithm SHA256 $Path).Hash.ToLower() }

function New-OutDir {
    if (-not $Out) { throw '-Out <directory> is required' }
    New-Item -ItemType Directory -Force $Out | Out-Null
    (Resolve-Path $Out).Path
}

function Read-WrgFlash([string]$Prefix) {
    Invoke-OpenOcd 'wrg1.cfg' @("wrg1_dump $(Convert-TclPath $Prefix)")
    $parts = 0..15 | ForEach-Object { '{0}.{1:x2}' -f $Prefix, $_ }
    $stream = [IO.File]::Create("$Prefix.bin")
    try {
        foreach ($part in $parts) {
            $bytes = [IO.File]::ReadAllBytes($part)
            if ($bytes.Length -ne 0x40000) { throw "$part has $($bytes.Length) bytes, expected 262144" }
            $stream.Write($bytes, 0, $bytes.Length)
        }
    } finally { $stream.Dispose() }
    Remove-Item $parts
    "$Prefix.bin"
}

function Assert-BridgeImage([byte[]]$Bytes, [string]$Name) {
    if ($Bytes.Length -le 0xB000 -or $Bytes.Length -gt 0x200000) { throw "$Name has an unexpected size" }
    $signature = [Text.Encoding]::ASCII.GetString($Bytes, 0xB008, 8)
    if ($signature -ne '81958711') { throw "$Name has no image 2 signature at 0xB008" }
    for ($i = 0x9000; $i -lt 0xB000; $i++) {
        if ($Bytes[$i] -ne 0xFF) { throw "$Name writes into 0x9000-0xAFFF; refusing" }
    }
}

function Get-WrgIdentity {
    if (-not $Backup) { throw 'Pass -Backup with the original WRG1 dump' }
    $path = (Resolve-Path -LiteralPath $Backup).Path
    if ((Get-Content -LiteralPath "$path.sha256" -ErrorAction Stop).Split(' ')[0] -ne (Get-Sha256 $path)) { throw 'Invalid WRG1 backup checksum' }
    $data = [IO.File]::ReadAllBytes($path)
    if ($data.Length -ne 0x400000 -or [BitConverter]::ToUInt32($data,0x9000) -ne 0x177000) { throw 'Unsupported WRG1 flash layout' }
    if (@($data[0x174000..0x176fff] -ne 255).Count -ne 0) { throw 'Expected a stock backup with blank configuration and counter pages' }
    $mac = $data[0xa2e1..0xa2e6]
    if (($mac[0] -band 1) -or ($mac -join '') -eq '000000') { throw 'Invalid backup MAC' }
    '{' + ($mac -join ' ') + '}'
}

function Get-RadioCheck {
    if (-not $Backup) { throw 'Pass -Backup with the original TYZS3 prefix' }
    $prefix = Get-FullPath $Backup
    $manifest = Get-Content -LiteralPath "$prefix.sha256" -ErrorAction Stop
    foreach ($region in 'main','bootloader','userdata','lockbits','devinfo') {
        $path = "$prefix-$region.bin"
        if ("$(Get-Sha256 $path)  $(Split-Path -Leaf $path)" -cnotin $manifest) { throw "Invalid backup for $region" }
    }
    if ((Get-Item -LiteralPath "$prefix-devinfo.bin").Length -ne 2048) { throw 'Wrong DEVINFO length' }
    "verify_image $(Convert-TclPath "$prefix-devinfo.bin") 0x0fe08000 bin"
}

$stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
switch ($Action) {
    'wrg1-id' { Invoke-OpenOcd 'wrg1.cfg' @('wrg1_check_id', 'rtl8710_flash_read_mac') }

    'wrg1-backup' {
        $dir = New-OutDir
        $first = Read-WrgFlash (Join-Path $dir "wrg1-$stamp-a")
        $second = Read-WrgFlash (Join-Path $dir "wrg1-$stamp-b")
        $hash = Get-Sha256 $first
        if ($hash -ne (Get-Sha256 $second)) { throw "The two WRG1 reads differ; keep both and check the wiring" }
        Remove-Item $second
        $final = Join-Path $dir "wrg1-$stamp.bin"
        Move-Item $first $final
        "$hash  wrg1-$stamp.bin" | Set-Content -Encoding ascii "$final.sha256"
        "WRG1 backup: $final ($hash), read twice and identical"
    }

    'wrg1-flash' {
        if (-not $Image) { throw '-Image <ram_all.bin> is required' }
        $identity = Get-WrgIdentity
        if (-not $ForgetWifi) { throw 'Supply -ForgetWifi to clear the stock Wi-Fi profile' }
        $bytes = [IO.File]::ReadAllBytes((Assert-Listed $Image))
        $ascii = [Text.Encoding]::ASCII.GetString($bytes)
        if (-not $ascii.Contains('QC-WRG1-config-v1')) { throw 'Expected a q5 bridge' }
        $web = $ascii.LastIndexOf('QC5-HTTPS-v1', [StringComparison]::Ordinal)
        if ($web -lt 0 -or $web + 760 -gt $bytes.Length -or
            [BitConverter]::ToUInt32($bytes,$web+112) -notin (1..640)) {
            throw 'Missing personalized HTTPS certificate'
        }
        $offset = $ascii.LastIndexOf('QC4-SEED-v1', [StringComparison]::Ordinal)
        if ($offset -lt 0 -or $offset + 140 -gt $bytes.Length -or
            $ascii.Substring($offset+80,24) -cnotmatch '^[a-f0-9]{24}$' -or
            $ascii.Substring($offset+105,24) -cnotmatch '^[a-f0-9]{24}$' -or
            [BitConverter]::ToUInt32($bytes,$offset+132) -ne 0) {
            throw 'Run python tools/provision.py and select the private wired image'
        }
        Assert-BridgeImage $bytes $Image
        $temp = New-Scratch
        $head = Join-Path $temp 'head.bin'
        $tail = Join-Path $temp 'tail.bin'
        Write-Slice $bytes 0 0x9000 $head
        Write-Slice $bytes 0xB000 ($bytes.Length - 0xB000) $tail
        $forget = [int][bool]$ForgetWifi
        try {
            Invoke-OpenOcd 'wrg1.cfg' @("wrg1_write_image $(Convert-TclPath $head) $(Convert-TclPath $tail) $(Convert-TclPath $temp) $forget $identity")
        } finally { Remove-Item -Recurse $temp }
        'WRG1 bridge written and verified; 0x9000-0xAFFF left as it was'
    }

    'wrg1-restore' {
        $identity = Get-WrgIdentity
        $bytes = [IO.File]::ReadAllBytes((Get-FullPath $Backup))
        $temp = New-Scratch
        $parts = foreach ($slice in @(@('head', 0, 0x9000), @('mid', 0x9000, 0x2000), @('tail', 0xB000, 0x3F5000))) {
            $file = Join-Path $temp "$($slice[0]).bin"
            Write-Slice $bytes $slice[1] $slice[2] $file
            Convert-TclPath $file
        }
        try {
            Invoke-OpenOcd 'wrg1.cfg' @("wrg1_restore $($parts -join ' ') 0 $identity")
        } finally { Remove-Item -Recurse $temp }
        'WRG1 restored from backup'
    }

    'tyzs3-info' { Invoke-OpenOcd 'tyzs3.cfg' @('tyzs3_info') }

    'tyzs3-backup' {
        $dir = New-OutDir
        $regions = 'main', 'bootloader', 'userdata', 'lockbits', 'devinfo'
        $a = Join-Path $dir "tyzs3-$stamp-a"
        $b = Join-Path $dir "tyzs3-$stamp-b"
        Invoke-OpenOcd 'tyzs3.cfg' @("tyzs3_backup $(Convert-TclPath $a)")
        Invoke-OpenOcd 'tyzs3.cfg' @("tyzs3_backup $(Convert-TclPath $b)")
        $lines = foreach ($region in $regions) {
            $hash = Get-Sha256 "$a-$region.bin"
            if ($hash -ne (Get-Sha256 "$b-$region.bin")) { throw "The two TYZS3 reads of $region differ" }
            Remove-Item "$b-$region.bin"
            $final = Join-Path $dir "tyzs3-$stamp-$region.bin"
            Move-Item "$a-$region.bin" $final
            "$hash  tyzs3-$stamp-$region.bin"
        }
        $lines | Set-Content -Encoding ascii (Join-Path $dir "tyzs3-$stamp.sha256")
        $lines
        "TYZS3 backup prefix: $(Join-Path $dir "tyzs3-$stamp") (read twice, identical)"
    }

    'tyzs3-flash' {
        if (-not $App) { throw '-App <QC-ZB-GW-TYZS3-router-*-app.bin> is required' }
        $verified = Assert-Listed $App
        $bytes = [IO.File]::ReadAllBytes($verified)
        if ($bytes.Length -gt 0x77000 -or -not [Text.Encoding]::ASCII.GetString($bytes).Contains('TYZS3-router') -or $App -notlike '*-app.bin') { throw 'Expected router application binary' }
        $commands = @('tyzs3_info', (Get-RadioCheck), "tyzs3_write_app $(Convert-TclPath $verified)")
        $commands += 'reset run'
        Invoke-OpenOcd 'tyzs3.cfg' $commands
        'TYZS3 written and verified'
    }

    'tyzs3-restore' {
        Invoke-OpenOcd 'tyzs3.cfg' @('tyzs3_info', (Get-RadioCheck), "tyzs3_restore $(Convert-TclPath $Backup)", 'reset run')
        'TYZS3 restored from backup'
    }
}
