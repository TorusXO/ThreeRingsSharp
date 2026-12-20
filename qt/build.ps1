param(
    [string]$QtDirectory = 'C:/qt/6.11.2/mingw_64',
    [string]$QtToolsDirectory = 'C:/qt/Tools',
    [string]$JdkDirectory = 'C:/Program Files/Android/openjdk/jdk-21.0.8',
    [string]$BuildDirectory = "$PSScriptRoot/../.local/qt-build-trs",
    [string]$Destination = "$PSScriptRoot/../.local/ThreeRingsStudio"
)
$ErrorActionPreference = 'Stop'
$repo = Split-Path $PSScriptRoot -Parent
$build = [IO.Path]::GetFullPath($BuildDirectory)
$dest = [IO.Path]::GetFullPath($Destination)
function Remove-ManagedDestinationChild([string]$RelativePath) {
    $root = $dest.TrimEnd([IO.Path]::DirectorySeparatorChar, [IO.Path]::AltDirectorySeparatorChar)
    $target = [IO.Path]::GetFullPath((Join-Path $root $RelativePath))
    if (-not $target.StartsWith($root + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)) {
        throw "Refusing to remove a path outside the release directory: $target"
    }
    if (Test-Path -LiteralPath $target) { Remove-Item -LiteralPath $target -Recurse -Force }
}
$env:PATH = "$QtToolsDirectory/mingw1310_64/bin;$QtDirectory/bin;" + $env:PATH
$cmake = "$QtToolsDirectory/CMake_64/bin/cmake.exe"
& $cmake -S $PSScriptRoot -B $build -G Ninja "-DCMAKE_MAKE_PROGRAM=$QtToolsDirectory/Ninja/ninja.exe" "-DCMAKE_PREFIX_PATH=$QtDirectory" -DCMAKE_BUILD_TYPE=Release
if ($LASTEXITCODE) { throw 'CMake configuration failed' }
& $cmake --build $build
if ($LASTEXITCODE) { throw 'C++ build failed' }
New-Item -ItemType Directory -Force "$dest/backend", "$build/java" | Out-Null
foreach ($stale in @('backend/lwjgl2', 'backend/preview-native', 'backend/lwjgl2-LICENSE.txt', 'backend/__pycache__')) {
    Remove-ManagedDestinationChild $stale
}
& "$JdkDirectory/bin/javac.exe" --release 11 -d "$build/java" "$repo/tools/knight-animations/KnightAnimationExport.java" "$repo/tools/knight-animations/SceneExport.java" "$repo/tools/knight-animations/ModelInspect.java" "$repo/tools/knight-animations/AnimationCatalog.java" "$repo/tools/knight-animations/RecipeBinaryExport.java"
if ($LASTEXITCODE) { throw 'Java helper compilation failed' }
& "$JdkDirectory/bin/jar.exe" --create --file "$dest/backend/trs-export.jar" -C "$build/java" .
if ($LASTEXITCODE) { throw 'Backend packaging failed' }
$recipeSource = "$repo/tools/knight-animations"
New-Item -ItemType Directory -Force "$build/recipe-compat-stubs", "$build/recipe-compat" | Out-Null
$stubSources = @(Get-ChildItem -LiteralPath "$recipeSource/recipe-compat-stubs" -Recurse -Filter '*.java' | Select-Object -ExpandProperty FullName)
& "$JdkDirectory/bin/javac.exe" --release 11 -d "$build/recipe-compat-stubs" $stubSources
if ($LASTEXITCODE) { throw 'Recipe compatibility stubs failed to compile' }
& "$JdkDirectory/bin/javac.exe" --release 11 -cp "$build/recipe-compat-stubs" -d "$build/recipe-compat" "$recipeSource/recipe-compat-src/com/threerings/projectx/craft/config/RecipeConfig.java"
if ($LASTEXITCODE) { throw 'Recipe compatibility shim failed to compile' }
& "$JdkDirectory/bin/jar.exe" --create --file "$dest/backend/recipe-compat.jar" -C "$build/recipe-compat" .
if ($LASTEXITCODE) { throw 'Recipe compatibility packaging failed' }
Copy-Item -LiteralPath "$build/ThreeRingsStudio.exe" -Destination $dest
dotnet build "$PSScriptRoot/legacy-animation/LegacyAnimation.csproj" -c Release --artifacts-path "$build/dotnet" -o "$build/legacy" --nologo
if ($LASTEXITCODE) { throw 'Legacy C# exporter build failed' }
New-Item -ItemType Directory -Force "$dest/backend/legacy" | Out-Null
Get-ChildItem -LiteralPath "$build/legacy" -File | Where-Object {
    $_.Extension -in @('.exe', '.dll', '.config') -or $_.Name -match '-(LICENSE|NOTICES)\.'
} |
    Copy-Item -Destination "$dest/backend/legacy"
Copy-Item -LiteralPath "$PSScriptRoot/legacy-animation/import_legacy_animation.py" -Destination "$dest/backend"
Copy-Item -LiteralPath "$PSScriptRoot/local_animation.py" -Destination "$dest/backend"
$backendScripts = @(
    'attach_model_blender.py', 'build_blend.py', 'export_recipes.py', 'import_blender.py',
    'import_scene_blender.py', 'rename_ue_bones.py', 'retarget_ue.py', 'test_scene_blender.py',
    'validate_blender.py', 'validate_fbx.py', 'validate_ue_retarget.py'
)
$backendScripts | ForEach-Object { Copy-Item -LiteralPath "$recipeSource/$_" -Destination "$dest/backend" }
# These compatibility configs are already part of the original repository.
Copy-Item -LiteralPath "$repo/ThreeRingsSharp/ConfigRefs/scene_global.xml", "$repo/ThreeRingsSharp/ConfigRefs/placeable.xml" -Destination "$dest/backend"
Copy-Item -LiteralPath "$repo/ThreeRingsSharp/ConfigRefs/recipe.xml", "$repo/ThreeRingsSharp/ConfigRefs/recipe_property.xml" -Destination "$dest/backend"
Copy-Item -LiteralPath "$PSScriptRoot/scene-names.tsv", "$PSScriptRoot/scene-fingerprints.tsv" -Destination "$dest/backend"
& "$QtDirectory/bin/windeployqt.exe" --release --no-translations --no-opengl-sw --compiler-runtime "$dest/ThreeRingsStudio.exe"
if ($LASTEXITCODE) { throw 'Qt deployment failed' }
Copy-Item -LiteralPath "$repo/LICENSE" -Destination "$dest/LICENSE-ThreeRingsSharp.txt"
Copy-Item -LiteralPath "$repo/_LICENSES_EXTERNAL.MD" -Destination $dest
Copy-Item -LiteralPath "$PSScriptRoot/README.md" -Destination "$dest/README.md"
if (Test-Path "$QtDirectory/../../Licenses") { Copy-Item "$QtDirectory/../../Licenses" "$dest/Qt-Licenses" -Recurse -Force }
$version = (Select-String -LiteralPath "$build/CMakeCache.txt" -Pattern '^CMAKE_PROJECT_VERSION:STATIC=(.+)$').Matches.Groups[1].Value
$identity = [ordered]@{
    version = "$version-preview"; profile = 'Release / Qt 6 / MinGW x64'; builtUtc = [DateTime]::UtcNow.ToString('o')
    qtVersion = (& "$QtDirectory/bin/qmake.exe" -query QT_VERSION)
    commit = (& git -C $repo rev-parse HEAD)
    sourceDirty = [bool](& git -C $repo status --porcelain --untracked-files=no -- qt tools/knight-animations ThreeRingsSharp/ConfigRefs LICENSE _LICENSES_EXTERNAL.MD)
    executableSha256 = (Get-FileHash "$dest/ThreeRingsStudio.exe" -Algorithm SHA256).Hash
    backendSha256 = (Get-FileHash "$dest/backend/trs-export.jar" -Algorithm SHA256).Hash
    recipeCompatSha256 = (Get-FileHash "$dest/backend/recipe-compat.jar" -Algorithm SHA256).Hash
}
$identity | ConvertTo-Json | Set-Content -Encoding utf8 "$dest/build-identity.json"
Write-Output "Built: $dest/ThreeRingsStudio.exe"
