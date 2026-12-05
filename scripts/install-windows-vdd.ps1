#Requires -Version 5.1
<#
.SYNOPSIS
    Installs an open-source Windows IddCx Virtual Display Driver (MttVDD) and creates the Root\MttVDD device node.
.DESCRIPTION
    Elevates to Administrator via UAC if needed, ensures mttvdd.inf is installed in the Driver Store
    (bundled drivers\vdd -> winget -> GitHub Releases), and creates the Root\MttVDD PnP device node
    so v-moni can detect and use the Virtual Display Driver immediately.
#>

$ErrorActionPreference = 'Stop'

$identity = [Security.Principal.WindowsIdentity]::GetCurrent()
$principal = New-Object Security.Principal.WindowsPrincipal($identity)
if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    Write-Host 'Requesting Administrator privileges (UAC)...'
    Start-Process -FilePath 'powershell.exe' `
        -ArgumentList "-NoProfile -ExecutionPolicy Bypass -File `"$PSCommandPath`"" `
        -Verb RunAs -Wait
    exit $LASTEXITCODE
}

Write-Host '=== v-moni Windows IddCx Virtual Display Driver Setup ===' -ForegroundColor Cyan

function Test-VddDriverInStore {
    $out = pnputil /enum-drivers 2>&1 | Out-String
    return ($out -match 'mttvdd\.inf|sudovda\.inf')
}

function Test-VddDevicePresent {
    $dev = Get-PnpDevice -ErrorAction SilentlyContinue | Where-Object {
        $_.InstanceId -match 'MttVDD|SudoVDA|IddSample' -or
        $_.FriendlyName -match 'Virtual Display|MttVDD|SudoVDA'
    }
    return [bool]$dev
}

if (-not (Test-VddDriverInStore)) {
    $installed = $false
    $repoRoot = Split-Path -Parent $PSScriptRoot
    $bundledDir = Join-Path $repoRoot 'drivers\vdd'

    if (Test-Path $bundledDir) {
        $infs = Get-ChildItem -Path $bundledDir -Filter '*.inf' -Recurse -ErrorAction SilentlyContinue
        if ($infs) {
            Write-Host "Installing bundled IddCx driver from $bundledDir..."
            foreach ($inf in $infs) {
                pnputil /add-driver $inf.FullName /install
            }
            $installed = (Test-VddDriverInStore)
        }
    }

    if (-not $installed -and (Get-Command winget -ErrorAction SilentlyContinue)) {
        Write-Host 'Installing VirtualDrivers.Virtual-Display-Driver via winget...'
        winget install --id VirtualDrivers.Virtual-Display-Driver -e --accept-package-agreements --accept-source-agreements
        $installed = (Test-VddDriverInStore)
    }

    if (-not $installed) {
        Write-Host 'Downloading latest Virtual-Display-Driver release from GitHub...'
        $rel = Invoke-RestMethod 'https://api.github.com/repos/VirtualDrivers/Virtual-Display-Driver/releases/latest'
        $asset = $rel.assets | Where-Object { $_.name -match 'x64.*\.zip$' -or $_.name -match 'VDD.*\.zip$' } | Select-Object -First 1
        if ($asset) {
            $zip = Join-Path $env:TEMP 'vmoni-vdd.zip'
            $ext = Join-Path $env:TEMP 'vmoni-vdd'
            Invoke-WebRequest -Uri $asset.browser_download_url -OutFile $zip
            Expand-Archive -Path $zip -DestinationPath $ext -Force
            Get-ChildItem -Path $ext -Filter '*.inf' -Recurse | ForEach-Object {
                pnputil /add-driver $_.FullName /install
            }
            $installed = (Test-VddDriverInStore)
        }
    }

    if (-not $installed) {
        Write-Error 'Failed to install MttVDD driver package into Windows Driver Store.'
        exit 1
    }
}

if (-not (Test-VddDevicePresent)) {
    Write-Host 'Creating Root\MttVDD virtual display device node...'
    $infFile = Get-ChildItem -Path "$env:SystemRoot\System32\DriverStore\FileRepository\mttvdd.inf*" -Filter 'mttvdd.inf' -Recurse -ErrorAction SilentlyContinue | Select-Object -First 1
    if (-not $infFile) {
        Write-Error 'mttvdd.inf was not found in DriverStore.'
        exit 1
    }

    Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;

public static class VddDeviceCreator {
    [StructLayout(LayoutKind.Sequential)]
    public struct SP_DEVINFO_DATA {
        public uint cbSize;
        public Guid ClassGuid;
        public uint DevInst;
        public IntPtr Reserved;
    }

    [DllImport("setupapi.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    public static extern bool SetupDiGetINFClassW(string InfName, out Guid ClassGuid, System.Text.StringBuilder ClassName, uint ClassNameSize, out uint RequiredSize);

    [DllImport("setupapi.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    public static extern IntPtr SetupDiCreateDeviceInfoList(ref Guid ClassGuid, IntPtr hwndParent);

    [DllImport("setupapi.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    public static extern bool SetupDiCreateDeviceInfoW(IntPtr DeviceInfoSet, string DeviceName, ref Guid ClassGuid, string DeviceDescription, IntPtr hwndParent, uint CreationFlags, ref SP_DEVINFO_DATA DeviceInfoData);

    [DllImport("setupapi.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    public static extern bool SetupDiSetDeviceRegistryPropertyW(IntPtr DeviceInfoSet, ref SP_DEVINFO_DATA DeviceInfoData, uint Property, byte[] PropertyBuffer, uint PropertyBufferSize);

    [DllImport("setupapi.dll", SetLastError = true)]
    public static extern bool SetupDiCallClassInstaller(uint InstallFunction, IntPtr DeviceInfoSet, ref SP_DEVINFO_DATA DeviceInfoData);

    [DllImport("setupapi.dll", SetLastError = true)]
    public static extern bool SetupDiDestroyDeviceInfoList(IntPtr DeviceInfoSet);

    [DllImport("newdev.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    public static extern bool UpdateDriverForPlugAndPlayDevicesW(IntPtr hwndParent, string HardwareId, string FullInfPath, uint InstallFlags, out bool bRebootRequired);

    public static void CreateAndInstall(string infPath, string hardwareId) {
        Guid classGuid;
        var className = new System.Text.StringBuilder(64);
        uint req;
        if (!SetupDiGetINFClassW(infPath, out classGuid, className, (uint)className.Capacity, out req)) {
            throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error(), "SetupDiGetINFClassW failed");
        }
        IntPtr devInfo = SetupDiCreateDeviceInfoList(ref classGuid, IntPtr.Zero);
        if (devInfo == new IntPtr(-1)) {
            throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error(), "SetupDiCreateDeviceInfoList failed");
        }
        try {
            var devData = new SP_DEVINFO_DATA();
            devData.cbSize = (uint)Marshal.SizeOf(typeof(SP_DEVINFO_DATA));
            if (!SetupDiCreateDeviceInfoW(devInfo, className.ToString(), ref classGuid, null, IntPtr.Zero, 1 /* DICD_GENERATE_ID */, ref devData)) {
                throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error(), "SetupDiCreateDeviceInfoW failed");
            }
            byte[] hwBytes = System.Text.Encoding.Unicode.GetBytes(hardwareId + "\0\0");
            if (!SetupDiSetDeviceRegistryPropertyW(devInfo, ref devData, 1 /* SPDRP_HARDWAREID */, hwBytes, (uint)hwBytes.Length)) {
                throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error(), "SetupDiSetDeviceRegistryPropertyW failed");
            }
            if (!SetupDiCallClassInstaller(0x19 /* DIF_REGISTERDEVICE */, devInfo, ref devData)) {
                throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error(), "SetupDiCallClassInstaller failed");
            }
        } finally {
            SetupDiDestroyDeviceInfoList(devInfo);
        }
        bool reboot;
        if (!UpdateDriverForPlugAndPlayDevicesW(IntPtr.Zero, hardwareId, infPath, 1 /* INSTALLFLAG_FORCE */, out reboot)) {
            throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error(), "UpdateDriverForPlugAndPlayDevicesW failed");
        }
    }
}
"@

    [VddDeviceCreator]::CreateAndInstall($infFile.FullName, 'Root\MttVDD')
    Write-Host 'Root\MttVDD virtual display device created and bound!' -ForegroundColor Green
} else {
    Write-Host 'Virtual Display Driver device is already present.' -ForegroundColor Green
}

Write-Host 'Done! Return to v-moni and click "Re-run Pre-flight".' -ForegroundColor Cyan
