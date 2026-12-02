param([string]$Zig="zig", [string]$Out=(Join-Path $PSScriptRoot "dist"))
$ErrorActionPreference='Stop'
Push-Location -LiteralPath $PSScriptRoot
try {
    $targetDir=[IO.Path]::GetFullPath($Out)
    $pluginDir=Join-Path $targetDir 'plugins\smart-p'
    $null=New-Item -ItemType Directory -Path $pluginDir -Force
    $native=@('-std=c++17','-O2','-g0','-s','-DUNICODE','-D_UNICODE','-fms-extensions','-Iinclude','-Ibridge')
    $core=@('src/rules/builtin_rules.cpp','src/rules/predicates.cpp','src/rules/evaluator.cpp','src/engine/decider.cpp','src/engine/clash_dp.cpp','src/engine/global_repair.cpp','src/engine/tactical_planner.cpp')
    & $Zig c++ @native plugin/main.cpp src/config/toggle_store.cpp src/ui/d2d_widgets.cpp src/ui/overlay_window.cpp @core -o (Join-Path $pluginDir 'SmartP.Strategy.exe') -ld2d1 -ldwrite -ldwmapi -lwindowscodecs -lole32 -lgdi32 -luser32 -luuid
    if($LASTEXITCODE){throw 'Native plugin build failed'}
    Copy-Item -LiteralPath plugin/plugin.json -Destination $pluginDir -Force
    $csc=Join-Path $env:WINDIR 'Microsoft.NET\Framework64\v4.0.30319\csc.exe'
    & $csc /nologo /optimize+ /target:winexe /platform:x64 /codepage:65001 /r:System.Windows.Forms.dll /r:System.Drawing.dll /r:System.Web.Extensions.dll '/win32icon:host\loader.ico' '/win32manifest:host\loader.manifest' '/resource:host\loader.ico,loader.ico' ("/out:"+(Join-Path $targetDir 'SmartP.Loader.exe')) host\*.cs
    if($LASTEXITCODE){throw 'Manager build failed'}
} finally {Pop-Location}
