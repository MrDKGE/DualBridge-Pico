$ErrorActionPreference = 'Stop'
Set-Location -LiteralPath (Split-Path $PSScriptRoot)
if ($env:PROCESSOR_ARCHITECTURE -ne 'AMD64') { throw 'Run this build on Windows x64.' }
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
Add-Type -AssemblyName System.IO.Compression.FileSystem

function Invoke-Checked {
    param($Program)
    & $Program @args
    if ($LASTEXITCODE -ne 0) { throw "$Program $args failed (exit $LASTEXITCODE)." }
}

$cache = Join-Path $PWD '.pico-sdk'
New-Item -ItemType Directory -Force -Path $cache | Out-Null
function Get-ArchiveHash($Path) {
    $stream = [IO.File]::OpenRead($Path)
    $sha = [Security.Cryptography.SHA256]::Create()
    try { [BitConverter]::ToString($sha.ComputeHash($stream)).Replace('-', '') }
    finally { $stream.Dispose(); $sha.Dispose() }
}

function Expand-Tool {
    param($Url, $Hash, $Directory, $RequiredFile)
    $archive = Join-Path $cache ($Url.Split('/')[-1])
    $destination = Join-Path $cache $Directory
    $marker = Join-Path $cache "$Hash.ready"
    if ((Test-Path $marker) -and (Test-Path (Join-Path $destination $RequiredFile))) { return }
    if (!(Test-Path $archive) -or (Get-ArchiveHash $archive) -ne $Hash) {
        Write-Host "Downloading $Url"
        $client = New-Object Net.WebClient
        try {
            for ($attempt = 1; ; $attempt++) {
                try { $client.DownloadFile($Url, "$archive.part"); break }
                catch { if ($attempt -ge 3) { throw }; Start-Sleep -Seconds 2 }
            }
        } finally { $client.Dispose() }
        if ((Get-ArchiveHash "$archive.part") -ne $Hash) { throw "SHA256 mismatch for $Url" }
        Move-Item -LiteralPath "$archive.part" -Destination $archive -Force
    }
    Write-Host "Extracting $(Split-Path $archive -Leaf)"
    New-Item -ItemType Directory -Force -Path $destination | Out-Null
    # Bootstrap Python with .NET, then use its ZIP reader for the larger archives.
    if ($RequiredFile -eq 'python.exe') {
        # The embedded distribution is flat. Allow retry after partial extraction.
        $zip = [IO.Compression.ZipFile]::OpenRead($archive)
        try {
            foreach ($entry in $zip.Entries) {
                [IO.Compression.ZipFileExtensions]::ExtractToFile(
                    $entry, (Join-Path $destination $entry.Name), $true)
            }
        } finally { $zip.Dispose() }
    } else {
        Invoke-Checked "$cache/python/python.exe" -m zipfile -e $archive $destination
    }
    if (!(Test-Path (Join-Path $destination $RequiredFile))) { throw "Missing $RequiredFile after extraction." }
    New-Item -ItemType File -Force -Path $marker | Out-Null
}

Expand-Tool 'https://www.python.org/ftp/python/3.12.10/python-3.12.10-embed-amd64.zip' `
    '4acbed6dd1c744b0376e3b1cf57ce906f9dc9e95e68824584c8099a63025a3c3' python python.exe
# Keep ZIP builds self-contained even if this PC already has Git.
if (!(Test-Path .git) -or !(Get-Command git.exe -ErrorAction SilentlyContinue)) {
    Expand-Tool 'https://github.com/git-for-windows/git/releases/download/v2.56.1.windows.2/MinGit-2.56.1.2-64-bit.zip' `
        'e9a9cad9be796c049d2bf709aadb728d85615011675b8e0c67548bda66f30d28' git 'cmd/git.exe'
    $env:PATH = "$cache/git/cmd;$env:PATH"
}

# GitHub ZIPs have no submodule metadata. Keep these pins in sync with the gitlinks.
function Get-ZipDependency($Directory, $Url, $Revision) {
    if (!(Test-Path "$Directory/.git")) {
        if ((Test-Path $Directory) -and (Get-ChildItem -Force $Directory)) {
            throw "Expected an empty $Directory. Move your existing files aside before retrying."
        }
        Invoke-Checked git.exe init -q $Directory
    }
    $head = git.exe -C $Directory rev-parse --verify --quiet HEAD
    if ($head -eq $Revision) { return }
    if ($head) { throw "Unexpected revision in $Directory. Expected $Revision." }
    Invoke-Checked git.exe -C $Directory fetch --depth 1 $Url $Revision
    Invoke-Checked git.exe -C $Directory checkout --detach $Revision
}

Write-Host 'Preparing firmware sources'
if (Test-Path .git) {
    Invoke-Checked git.exe submodule update --init --depth 1 -- lib/WDL lib/opus
} else {
    Get-ZipDependency lib/WDL https://github.com/justinfrankel/WDL.git afc0f78dca4a1743a948839ac75f4d7059d739c3
    Get-ZipDependency lib/opus https://github.com/xiph/opus.git 2d862ea14b233e5a3f3afaf74d96050691af3cd5
}
$sdk = Join-Path $PWD 'pico-sdk'
if (!(Test-Path "$sdk/.git")) {
    Invoke-Checked git.exe clone --depth 1 --branch 2.3.1 https://github.com/raspberrypi/pico-sdk.git $sdk
}
if ((Invoke-Checked git.exe -C $sdk rev-parse HEAD) -ne '079c6f39023649b154152db30f1d781e884879bc') {
    throw 'Expected Pico SDK 2.3.1. Move the existing pico-sdk folder aside and retry.'
}
Invoke-Checked git.exe -C $sdk submodule update --init --depth 1 -- lib/btstack lib/cyw43-driver lib/lwip
$usb = "$sdk/lib/tinyusb"
$revision = '98741b55959564746998d0453c32d87064629d7c'
if (!(Test-Path "$usb/.git")) {
    Invoke-Checked git.exe -C $sdk submodule update --init --depth 1 -- lib/tinyusb
}
if ((Invoke-Checked git.exe -C $usb rev-parse HEAD) -ne $revision) {
    Invoke-Checked git.exe -C $usb fetch --depth 1 origin $revision
    Invoke-Checked git.exe -C $usb checkout --detach $revision
}

$pico = 'https://github.com/raspberrypi/pico-sdk-tools/releases/download/v2.3.1-0'
$packages = 'https://files.pythonhosted.org/packages'
Expand-Tool 'https://developer.arm.com/-/media/Files/downloads/gnu/14.2.rel1/binrel/arm-gnu-toolchain-14.2.rel1-mingw-w64-x86_64-arm-none-eabi.zip' `
    'f074615953f76036e9a51b87f6577fdb4ed8e77d3322a6f68214e92e7859888f' arm 'bin/arm-none-eabi-gcc.exe'
Expand-Tool 'https://github.com/Kitware/CMake/releases/download/v3.31.3/cmake-3.31.3-windows-x86_64.zip' `
    'd41e863589a3c152b1d14ecac2ffd1926f29aba64528984fcda8fd2b630f44ff' '.' 'cmake-3.31.3-windows-x86_64/bin/cmake.exe'
Expand-Tool 'https://github.com/ninja-build/ninja/releases/download/v1.12.1/ninja-win.zip' `
    'f550fec705b6d6ff58f2db3c374c2277a37691678d6aba463adcbb129108467a' '.' ninja.exe
Expand-Tool "$pico/pico-sdk-tools-2.3.1-x64-win.zip" `
    'c5d18dae371eb088da61a038ccf56a23fbd19171a319461efebeae1646c06ade' '.' 'pioasm/pioasm.exe'
Expand-Tool "$pico/picotool-2.3.1-x64-win.zip" `
    '68730be0813f8f35be2cca147cf7f1572662d5dcf0f5ba468e02a6dd9e85db2b' '.' 'picotool/picotool.exe'
Expand-Tool "$packages/70/3d/de7be9bd1addabe6d8a1369381f8a080400c349850e978689c5e18287957/unicorn-2.1.4-cp37-abi3-win_amd64.whl" `
    'd7107500c64ce5c168fbff6bef9485b5db1350050036f4cea568650cf8bdbdf5' python 'unicorn/__init__.py'
Expand-Tool "$packages/46/2a/f9697576603dae937727827505a6126a066affb227034e77e6f9068910da/pyelftools-0.33-py3-none-any.whl" `
    'f215ad5f47d3f1373a21496a6c9e0707c622840d0622f23ff7ce08678b020036' python 'elftools/__init__.py'

$cmake = "$cache/cmake-3.31.3-windows-x86_64/bin/cmake.exe"
$python = "$cache/python/python.exe"
$env:PATH = "$cache/arm/bin;$cache;$cache/python;$env:PATH"
$configure = @()
if (Test-Path build/CMakeCache.txt) {
    $homeEntry = "CMAKE_HOME_DIRECTORY:INTERNAL=$($PWD.Path.Replace('\','/'))"
    if ((Get-Content build/CMakeCache.txt) -notcontains $homeEntry) {
        # CMake caches absolute paths. Regenerate after moving the project.
        $configure += '--fresh'
    }
}
Invoke-Checked $cmake @configure -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release `
    "-DPICO_SDK_PATH=$sdk" "-DPICO_TOOLCHAIN_PATH=$cache/arm" "-DPython3_EXECUTABLE=$python" `
    "-Dpioasm_DIR=$cache/pioasm" "-Dpicotool_DIR=$cache/picotool" -DFETCHCONTENT_FULLY_DISCONNECTED=ON
Invoke-Checked $cmake --build build --parallel 6
if (!(Get-Item build/DualBridgePico.uf2).Length) { throw 'Empty firmware file.' }
Invoke-Checked $python -B tests/smoke.py
Write-Host "Ready: $PWD\build\DualBridgePico.uf2"
