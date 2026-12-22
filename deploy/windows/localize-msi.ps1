# SPDX-License-Identifier: MIT
param([Parameter(Mandatory)][string]$Package, [Parameter(Mandatory)][string]$Architecture)
$ErrorActionPreference = 'Stop'
$Package = (Resolve-Path -LiteralPath $Package).Path
$folder = Split-Path -Parent $Package
Set-Location -LiteralPath $folder
$zh = Join-Path $folder 'localized-2052.msi'
$mst = Join-Path $folder 'localized-2052.mst'

# Reuse CPack's component and product GUIDs. Keep the cabinet and installation
# actions in the English base MSI and embed only the language differences.
$source = Get-Content -Raw -Encoding UTF8 -LiteralPath 'main.wxs'
$source = $source.Replace('Language="1033"', 'Language="2052"')
$source = $source.Replace('A later version of [ProductName] is already installed. Setup will now exit.', '已安装更高版本的 [ProductName]，安装程序将退出。')
$source = $source.Replace('product_fragment.wxi','fragment-2052.wxi')
$fragment = Get-Content -Raw -Encoding UTF8 -LiteralPath 'product_fragment.wxi'
$fragment = $fragment -replace 'Error="Microsoft Visual C\+\+ Redistributable [^"]+"', 'Error="需要 Microsoft Visual C++ v14.44 或更高版本运行库。请先安装相应架构的运行库，然后重新运行安装程序。"'
$fragment = $fragment.Replace('</Include>', '<UI><Error Id="2755" Message="Windows Installer 无法打开安装包 [3]（系统错误 [2]）。请将安装包复制到本地可访问的文件夹后重试。错误代码 2755。"/></UI></Include>')
Set-Content -LiteralPath 'main-2052.wxs' -Value $source -Encoding UTF8
Set-Content -LiteralPath 'fragment-2052.wxi' -Value $fragment -Encoding UTF8
& wix build -arch $Architecture -out $zh -culture zh-CN -culture en-US -ext WixToolset.Firewall.wixext -ext WixToolset.UI.wixext -ext WixToolset.Util.wixext -src directories.wxs -src files.wxs -src features.wxs -src main-2052.wxs
if ($LASTEXITCODE) { throw 'Failed to build zh-CN installer resources' }

$installer = New-Object -ComObject WindowsInstaller.Installer
$localized = $installer.OpenDatabase($zh, 0)
$base = $installer.OpenDatabase($Package, 1)
$language = $localized.OpenView("SELECT Value FROM Property WHERE Property='ProductLanguage'")
$language.Execute()
if ($language.Fetch().StringData(1) -ne '2052') { throw 'Missing localized ProductLanguage' }
$language.Close()
if (!$localized.GenerateTransform($base, $mst)) { throw 'No language transform generated' }
$localized.CreateTransformSummaryInfo($base, $mst, 32, 0)
$view = $base.OpenView('INSERT INTO `_Storages` (`Name`, `Data`) VALUES (?, ?)')
$row = $installer.CreateRecord(2)
$row.StringData(1) = '2052'
$row.SetStream(2, $mst)
$view.Execute($row)
$view.Close()
$summary = $base.SummaryInformation(1)
$summary.Property(7) = ($summary.Property(7) -split ';')[0] + ';1033,2052'
$summary.Persist()
$base.Commit()
# Re-open the transformed tables in memory. Do not commit these test edits.
$base.ApplyTransform($mst, 32)
foreach ($test in @(
    @{ Query = "SELECT Text FROM Control WHERE Dialog_='WelcomeDlg' AND Control='Title'"; Match = '安装' },
    @{ Query = "SELECT Target FROM CustomAction WHERE Action='ShowVCRedistError'"; Match = '运行库' },
    @{ Query = "SELECT Message FROM Error WHERE Error=2755"; Match = '安装包' }
)) {
    $check = $base.OpenView($test.Query)
    $check.Execute()
    if ($check.Fetch().StringData(1) -notmatch $test.Match) { throw "Missing translation in $($test.Query)" }
    $check.Close()
}
Write-Output 'Verified MSI language resources: en-US, zh-CN'
