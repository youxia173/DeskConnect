# SPDX-License-Identifier: MIT
param([Parameter(Mandatory)][string]$Directory)
$ErrorActionPreference = 'Stop'

# Check the final artifacts, including the actual MSI install paths, without installing.
function Get-MsiFiles([string]$Path) {
    $installer = New-Object -ComObject WindowsInstaller.Installer
    $db = $installer.OpenDatabase($Path, 0)
    $dirs = @{}
    $view = $db.OpenView('SELECT Directory,Directory_Parent,DefaultDir FROM Directory')
    $view.Execute()
    while ($row = $view.Fetch()) {
        $dirs[$row.StringData(1)] = @($row.StringData(2), ($row.StringData(3).Split(':')[0].Split('|')[-1]))
    }
    $view.Close()
    $view = $db.OpenView('SELECT File.FileName, Component.Directory_ FROM File, Component WHERE File.Component_=Component.Component')
    $view.Execute()
    while ($row = $view.Fetch()) {
        $file = $row.StringData(1).Split('|')[-1]
        $id = $row.StringData(2)
        while ($id -and $id -ne 'INSTALL_ROOT') {
            $parent, $name = $dirs[$id]
            $file = "$name/$file"
            $id = $parent
        }
        if ($id -eq 'INSTALL_ROOT') { $file }
    }
    $view.Close()
}

$required = @(
    'DeskConnect.exe', 'deskconnect-core.exe', 'deskconnect-rtc.exe', 'deskconnect-rtc-NOTICES.txt',
    'Qt6Core.dll', 'Qt6Bluetooth.dll', 'avcodec-62.dll', 'avutil-60.dll', 'swscale-9.dll', 'swresample-6.dll',
    'plugins/platforms/qwindows.dll', 'qt.conf', 'plugins/tls/qopensslbackend.dll', 'libcrypto-3-x64.dll', 'libssl-3-x64.dll'
)
foreach ($filter in '*.msi', '*-portable.zip', '*-portable.7z') {
    $packages = @(Get-ChildItem -LiteralPath $Directory -File -Filter $filter)
    if (!$packages.Count) { throw "No package matching $filter" }
    foreach ($package in $packages) {
        $expected = $required
        if ($package.Extension -eq '.msi') {
            $files = @(Get-MsiFiles $package.FullName)
        } else {
            $entries = & cmake -E tar tf $package.FullName
            if ($LASTEXITCODE) { throw "Cannot list $package" }
            $files = $entries -replace '\\', '/' -replace '^[^/]+/', ''
            $expected += 'settings/DeskConnect.conf'
        }
        foreach ($file in $expected) {
            if ($files -notcontains $file) { throw "$($package.Name) missing $file" }
        }
        Write-Output "Verified Windows package including Qt OpenSSL: $($package.Name)"
    }
}
