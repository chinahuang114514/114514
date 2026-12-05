param([string]$Zig="zig", [string]$Out=(Join-Path $PSScriptRoot "dist"))
$ErrorActionPreference='Stop'
Push-Location -LiteralPath $PSScriptRoot
$versionRes=Join-Path ([IO.Path]::GetTempPath()) ([Guid]::NewGuid().ToString('N')+'.res')
try {
    $targetDir=[IO.Path]::GetFullPath($Out)
    $pluginDir=Join-Path $targetDir 'plugins\smart-p'
    $null=New-Item -ItemType Directory -Path $pluginDir -Force
    $native=@('-target','x86_64-windows-gnu','-mcpu=x86_64','-std=c++17','-O2','-g0','-s','-DUNICODE','-D_UNICODE','-fms-extensions','-Iinclude','-Ibridge')
    $core=@('src/rules/builtin_rules.cpp','src/rules/predicates.cpp','src/rules/evaluator.cpp','src/engine/decider.cpp','src/engine/clash_dp.cpp','src/engine/global_repair.cpp','src/engine/tactical_planner.cpp')
    & $Zig rc /c 65001 /fo $versionRes -- plugin/version.rc
    if($LASTEXITCODE){throw 'Plugin version resource build failed'}
    & $Zig c++ @native plugin/main.cpp src/config/toggle_store.cpp src/ui/d2d_widgets.cpp src/ui/overlay_window.cpp @core $versionRes -o (Join-Path $pluginDir '玻璃窗.智能P键.exe') -ld2d1 -ldwrite -ldwmapi -lwindowscodecs -lole32 -lgdi32 -luser32 -luuid
    if($LASTEXITCODE){throw 'Native plugin build failed'}
    Copy-Item -LiteralPath plugin/plugin.json -Destination $pluginDir -Force
    $csc=Join-Path $env:WINDIR 'Microsoft.NET\Framework64\v4.0.30319\csc.exe'
    & $csc /nologo /optimize+ /target:winexe /platform:x64 /codepage:65001 /r:System.Windows.Forms.dll /r:System.Drawing.dll /r:System.Web.Extensions.dll /r:System.IO.Compression.FileSystem.dll '/win32icon:host\loader.ico' '/win32manifest:host\loader.manifest' '/resource:host\loader.ico,loader.ico' ("/out:"+(Join-Path $targetDir '玻璃窗.exe')) host\*.cs
    if($LASTEXITCODE){throw 'Manager build failed'}
} finally {
    if(Test-Path -LiteralPath $versionRes){Remove-Item -LiteralPath $versionRes}
    Pop-Location
}
