param(
    [Parameter(Mandatory)][string]$PluginDir,
    [Parameter(Mandatory)][string]$Output,
    [string]$WixTools
)
$ErrorActionPreference = 'Stop'
$source = (Resolve-Path "$PSScriptRoot/../..").Path
$plugin = (Resolve-Path -LiteralPath $PluginDir).Path
$version = (Get-Content -Raw -LiteralPath "$source/VERSION").Trim()
$dll = Get-Item -LiteralPath "$plugin/obs-plugins/64bit/glowbox.dll"
if ($dll.VersionInfo.FileVersion -ne "$version.0") {
    throw "Build the matching Glowbox $version plugin first."
}

if (!$WixTools) { $WixTools = Split-Path -Parent (Get-Command candle.exe -ErrorAction Stop).Source }
$tools = (Resolve-Path -LiteralPath $WixTools).Path
$out = (New-Item -ItemType Directory -Force -Path $Output).FullName
$intermediate = (New-Item -ItemType Directory -Force -Path "$out/msi-intermediate").FullName

# Windows Installer bitmap controls accept BMP. Scale the original illustration once for every page.
Add-Type -AssemblyName System.Drawing
$art = [Drawing.Image]::FromFile("$source/installer/illustration.jpg")
try {
    $portrait = [Drawing.Bitmap]::new(400,500,[Drawing.Imaging.PixelFormat]::Format24bppRgb)
    try {
        $graphics = [Drawing.Graphics]::FromImage($portrait)
        try {
            $graphics.InterpolationMode = [Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
            $graphics.DrawImage($art,0,0,$portrait.Width,$portrait.Height)
        } finally { $graphics.Dispose() }
        $portrait.Save("$intermediate/portrait.bmp",[Drawing.Imaging.ImageFormat]::Bmp)
    } finally { $portrait.Dispose() }
} finally { $art.Dispose() }

$defines = "-dVersion=$version","-dSourceRoot=$source","-dPluginRoot=$plugin","-dBrandingRoot=$intermediate"
& "$tools/candle.exe" -nologo -wx -arch x64 @defines -out "$intermediate\" "$PSScriptRoot/GlowboxCompositor.wxs" "$PSScriptRoot/GlowboxInstallerUi.wxs"
if ($LASTEXITCODE) { throw "WiX compile failed ($LASTEXITCODE)." }

$msi = Join-Path $out "Glowbox-Compositor-v$version-preview-windows-x64.msi"
& "$tools/light.exe" -nologo -wx -spdb -ext WixUIExtension -cultures:en-us -loc "$PSScriptRoot/GlowboxInstallerUi.en-us.wxl" -out $msi "$intermediate/GlowboxCompositor.wixobj" "$intermediate/GlowboxInstallerUi.wixobj"
if ($LASTEXITCODE) { throw "WiX link or validation failed ($LASTEXITCODE)." }
Get-FileHash -LiteralPath $msi
