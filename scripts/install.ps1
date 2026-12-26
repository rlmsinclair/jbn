#Requires -Version 5.1
<#
.SYNOPSIS
    JBN Installer for Windows — downloads, extracts, and hooks Steam games.
.DESCRIPTION
    One-click installer for JBN PC crossplay. Downloads the latest release,
    installs to %APPDATA%\jbn, finds supported Steam games, and sets up
    the DLL proxy hook automatically.
.PARAMETER Uninstall
    Remove JBN and restore original Steam DLLs.
.PARAMETER PS5
    Install to a jailbroken PS5 via FTP. Provide the PS5's IP address.
#>

param(
    [switch]$Uninstall,
    [string]$PS5,
    [switch]$PS5Uninstall,
    [string]$PS5UninstallIP,
    [string]$InstallDir
)

$ErrorActionPreference = "Stop"
$Repo = "rlmsinclair/jbn"

if (-not $InstallDir) {
    $InstallDir = Join-Path $env:APPDATA "jbn"
}

$BinDir = Join-Path $InstallDir "bin"
$ModuleDir = Join-Path $InstallDir "modules"

# --- Helpers ---

function Write-Info($msg)  { Write-Host "==> " -ForegroundColor Blue -NoNewline; Write-Host $msg -ForegroundColor White }
function Write-Ok($msg)    { Write-Host "==> " -ForegroundColor Green -NoNewline; Write-Host $msg }
function Write-Warn($msg)  { Write-Host "==> " -ForegroundColor Yellow -NoNewline; Write-Host $msg }
function Write-Err($msg)   { Write-Host "==> " -ForegroundColor Red -NoNewline; Write-Host $msg }

# --- Game definitions ---

$Games = @{
    "ELDEN RING NIGHTREIGN" = "jbn-mod-nightreign"
    "It Takes Two"          = "jbn-mod-it-takes-two"
}

# --- Find Steam libraries ---

function Find-SteamLibraries {
    $dirs = @()

    # Default Steam paths
    $candidates = @(
        "C:\Program Files (x86)\Steam\steamapps\common",
        "C:\Program Files\Steam\steamapps\common",
        "D:\SteamLibrary\steamapps\common",
        "E:\SteamLibrary\steamapps\common"
    )

    # Parse libraryfolders.vdf for custom library paths
    $vdfPaths = @(
        "C:\Program Files (x86)\Steam\steamapps\libraryfolders.vdf",
        "C:\Program Files\Steam\steamapps\libraryfolders.vdf"
    )

    foreach ($vdf in $vdfPaths) {
        if (Test-Path $vdf) {
            $content = Get-Content $vdf -Raw
            $matches = [regex]::Matches($content, '"path"\s+"([^"]+)"')
            foreach ($m in $matches) {
                $p = Join-Path $m.Groups[1].Value "steamapps\common"
                if (Test-Path $p) { $candidates += $p }
            }
        }
    }

    foreach ($d in $candidates) {
        if (Test-Path $d) { $dirs += $d }
    }

    return $dirs | Sort-Object -Unique
}

# --- Download release ---

function Install-JBN {
    Write-Info "Fetching latest release..."

    $release = Invoke-RestMethod "https://api.github.com/repos/$Repo/releases/latest"
    $asset = $release.assets | Where-Object { $_.name -like "*windows*" -or $_.name -like "*win*" } | Select-Object -First 1

    if (-not $asset) {
        # Fall back to any available archive (for testing)
        $asset = $release.assets | Where-Object { $_.name -like "*.zip" -or $_.name -like "*.tar.gz" } | Select-Object -First 1
    }

    if (-not $asset) {
        Write-Err "No Windows release found at https://github.com/$Repo/releases"
        exit 1
    }

    $tmpFile = Join-Path $env:TEMP "jbn-download.zip"
    $tmpDir = Join-Path $env:TEMP "jbn-extract"

    Write-Info "Downloading $($asset.name)..."
    Invoke-WebRequest -Uri $asset.browser_download_url -OutFile $tmpFile

    Write-Info "Extracting to $InstallDir..."
    New-Item -ItemType Directory -Force -Path $BinDir | Out-Null
    New-Item -ItemType Directory -Force -Path $ModuleDir | Out-Null

    if ($tmpFile -like "*.zip") {
        Expand-Archive -Path $tmpFile -DestinationPath $tmpDir -Force
    } else {
        # tar.gz — use tar
        New-Item -ItemType Directory -Force -Path $tmpDir | Out-Null
        tar xzf $tmpFile -C $tmpDir --strip-components=1
    }

    # Move files into place
    Get-ChildItem $tmpDir -Recurse -File | ForEach-Object {
        $dest = switch -Wildcard ($_.Name) {
            "jbn-daemon*" { Join-Path $BinDir $_.Name }
            "jbn-pc*"     { Join-Path $BinDir $_.Name }
            "steam_api64*" { Join-Path $BinDir $_.Name }
            "jbn-mod-*"   { Join-Path $ModuleDir $_.Name }
            default       { Join-Path $InstallDir $_.Name }
        }
        Copy-Item $_.FullName $dest -Force
    }

    Remove-Item $tmpFile -Force -ErrorAction SilentlyContinue
    Remove-Item $tmpDir -Recurse -Force -ErrorAction SilentlyContinue

    Write-Ok "Installed to $InstallDir"
}

# --- Install Steam hooks ---

function Install-SteamHooks {
    Write-Info "Searching for supported Steam games..."

    $hookSrc = Join-Path $BinDir "steam_api64.dll"
    $found = 0

    foreach ($steamDir in (Find-SteamLibraries)) {
        foreach ($gameName in $Games.Keys) {
            $gamePath = Join-Path $steamDir $gameName
            if (-not (Test-Path $gamePath)) { continue }

            $moduleName = $Games[$gameName]
            Write-Info "Found: $gameName"

            # Backup original DLL
            $origDll = Join-Path $gamePath "steam_api64.dll"
            $backupDll = Join-Path $gamePath "steam_api64_v.dll"

            if (Test-Path $origDll) {
                if (-not (Test-Path $backupDll)) {
                    Write-Info "  Backing up steam_api64.dll -> steam_api64_v.dll"
                    Copy-Item $origDll $backupDll
                } else {
                    Write-Info "  Backup already exists"
                }

                if (Test-Path $hookSrc) {
                    Copy-Item $hookSrc $origDll -Force
                    Write-Ok "  Installed hook proxy"
                } else {
                    Write-Warn "  Hook DLL not found: $hookSrc"
                }
            }

            # Copy game module
            $modSrc = Get-ChildItem $ModuleDir -Filter "${moduleName}.*" -ErrorAction SilentlyContinue | Select-Object -First 1
            if ($modSrc) {
                $modDir = Join-Path $gamePath "jbn-modules"
                New-Item -ItemType Directory -Force -Path $modDir | Out-Null
                Copy-Item $modSrc.FullName (Join-Path $modDir $modSrc.Name) -Force
                Write-Ok "  Installed module: $($modSrc.Name)"
            }

            $found++
        }
    }

    if ($found -eq 0) {
        Write-Warn "No supported Steam games found. You can install hooks manually later."
    } else {
        Write-Ok "Installed hooks for $found game(s)"
    }
}

# --- Add to PATH ---

function Add-ToPath {
    $currentPath = [Environment]::GetEnvironmentVariable("PATH", "User")
    if ($currentPath -notlike "*$BinDir*") {
        [Environment]::SetEnvironmentVariable("PATH", "$BinDir;$currentPath", "User")
        Write-Ok "Added $BinDir to user PATH"
    }
}

# --- Create start menu shortcut ---

function New-Shortcuts {
    $startMenu = Join-Path $env:APPDATA "Microsoft\Windows\Start Menu\Programs"
    $daemon = Join-Path $BinDir "jbn-daemon.exe"
    if (-not (Test-Path $daemon)) { $daemon = Join-Path $BinDir "jbn-daemon.elf" }

    if (Test-Path $daemon) {
        $WshShell = New-Object -comObject WScript.Shell
        $shortcut = $WshShell.CreateShortcut((Join-Path $startMenu "JBN Daemon.lnk"))
        $shortcut.TargetPath = $daemon
        $shortcut.WorkingDirectory = $InstallDir
        $shortcut.Description = "JBN — Jailbreak Network Daemon"
        $shortcut.Save()
        Write-Ok "Created Start Menu shortcut"
    }
}

# --- PS5 FTP install ---

function Install-PS5 {
    param([string]$IP)

    if (-not $IP) {
        Write-Err "Usage: .\install.ps1 -PS5 <PS5_IP_ADDRESS>"
        exit 1
    }

    Write-Info "Installing to PS5 at $IP..."

    $release = Invoke-RestMethod "https://api.github.com/repos/$Repo/releases/latest"
    $asset = $release.assets | Where-Object { $_.name -like "*ps5*" } | Select-Object -First 1

    if (-not $asset) {
        Write-Err "No PS5 release found"
        exit 1
    }

    $tmpFile = Join-Path $env:TEMP "jbn-ps5.tar.gz"
    $tmpDir = Join-Path $env:TEMP "jbn-ps5-extract"

    Write-Info "Downloading PS5 release..."
    Invoke-WebRequest -Uri $asset.browser_download_url -OutFile $tmpFile

    New-Item -ItemType Directory -Force -Path $tmpDir | Out-Null
    tar xzf $tmpFile -C $tmpDir --strip-components=1

    Write-Info "Uploading via FTP..."

    $ftpBase = "ftp://${IP}:2121/data/jbn"

    # Upload each file
    Get-ChildItem $tmpDir -Filter "*.elf" | ForEach-Object {
        Write-Info "  Uploading $($_.Name)..."
        $webclient = New-Object System.Net.WebClient
        $webclient.UploadFile("$ftpBase/$($_.Name)", $_.FullName)
    }
    Get-ChildItem $tmpDir -Filter "*.sprx" | ForEach-Object {
        Write-Info "  Uploading $($_.Name)..."
        $webclient = New-Object System.Net.WebClient
        $webclient.UploadFile("$ftpBase/$($_.Name)", $_.FullName)
    }
    if (Test-Path (Join-Path $tmpDir "modules")) {
        Get-ChildItem (Join-Path $tmpDir "modules") -Filter "*.sprx" | ForEach-Object {
            Write-Info "  Uploading modules/$($_.Name)..."
            $webclient = New-Object System.Net.WebClient
            $webclient.UploadFile("$ftpBase/modules/$($_.Name)", $_.FullName)
        }
    }

    Remove-Item $tmpFile -Force -ErrorAction SilentlyContinue
    Remove-Item $tmpDir -Recurse -Force -ErrorAction SilentlyContinue

    Write-Ok "PS5 installation complete! Load jbn-daemon.elf via Payload Manager."
}

# --- PS5 Uninstall via FTP ---

function Uninstall-PS5 {
    param([string]$IP)

    if (-not $IP) {
        Write-Err "Usage: .\install.ps1 -PS5Uninstall -PS5UninstallIP <PS5_IP_ADDRESS>"
        exit 1
    }

    Write-Info "Uninstalling JBN from PS5 at $IP..."

    $ftpBase = "ftp://${IP}:2121/data/jbn"

    try {
        # List and delete module files
        $request = [System.Net.FtpWebRequest]::Create("$ftpBase/modules/")
        $request.Method = [System.Net.WebRequestMethods+Ftp]::ListDirectory
        $response = $request.GetResponse()
        $reader = New-Object System.IO.StreamReader($response.GetResponseStream())
        while (-not $reader.EndOfStream) {
            $f = $reader.ReadLine()
            if ($f) {
                Write-Info "  Removing modules/$f..."
                $del = [System.Net.FtpWebRequest]::Create("$ftpBase/modules/$f")
                $del.Method = [System.Net.WebRequestMethods+Ftp]::DeleteFile
                $del.GetResponse() | Out-Null
            }
        }
        $reader.Close()
        $response.Close()

        # Remove modules directory
        $rmd = [System.Net.FtpWebRequest]::Create("$ftpBase/modules")
        $rmd.Method = [System.Net.WebRequestMethods+Ftp]::RemoveDirectory
        $rmd.GetResponse() | Out-Null
    } catch {
        Write-Warn "  modules/ directory not found or already removed"
    }

    try {
        # List and delete top-level files
        $request = [System.Net.FtpWebRequest]::Create("$ftpBase/")
        $request.Method = [System.Net.WebRequestMethods+Ftp]::ListDirectory
        $response = $request.GetResponse()
        $reader = New-Object System.IO.StreamReader($response.GetResponseStream())
        while (-not $reader.EndOfStream) {
            $f = $reader.ReadLine()
            if ($f -and $f -ne "modules") {
                Write-Info "  Removing $f..."
                $del = [System.Net.FtpWebRequest]::Create("$ftpBase/$f")
                $del.Method = [System.Net.WebRequestMethods+Ftp]::DeleteFile
                $del.GetResponse() | Out-Null
            }
        }
        $reader.Close()
        $response.Close()

        # Remove jbn directory
        $rmd = [System.Net.FtpWebRequest]::Create($ftpBase)
        $rmd.Method = [System.Net.WebRequestMethods+Ftp]::RemoveDirectory
        $rmd.GetResponse() | Out-Null
    } catch {
        Write-Warn "  /data/jbn/ not found or already removed"
    }

    Write-Ok "JBN removed from PS5."
}

# --- Uninstall ---

function Uninstall-JBN {
    Write-Info "Uninstalling JBN..."

    # Restore Steam hooks
    foreach ($steamDir in (Find-SteamLibraries)) {
        foreach ($gameName in $Games.Keys) {
            $gamePath = Join-Path $steamDir $gameName
            if (-not (Test-Path $gamePath)) { continue }

            $backupDll = Join-Path $gamePath "steam_api64_v.dll"
            $origDll = Join-Path $gamePath "steam_api64.dll"

            if (Test-Path $backupDll) {
                Move-Item $backupDll $origDll -Force
                Write-Ok "Restored steam_api64.dll in $gameName"
            }

            $modDir = Join-Path $gamePath "jbn-modules"
            if (Test-Path $modDir) { Remove-Item $modDir -Recurse -Force }
        }
    }

    # Remove from PATH
    $currentPath = [Environment]::GetEnvironmentVariable("PATH", "User")
    $newPath = ($currentPath -split ";" | Where-Object { $_ -ne $BinDir }) -join ";"
    [Environment]::SetEnvironmentVariable("PATH", $newPath, "User")

    # Remove shortcuts
    $startMenu = Join-Path $env:APPDATA "Microsoft\Windows\Start Menu\Programs"
    Remove-Item (Join-Path $startMenu "JBN Daemon.lnk") -Force -ErrorAction SilentlyContinue

    # Remove install
    Remove-Item $InstallDir -Recurse -Force -ErrorAction SilentlyContinue

    Write-Ok "JBN uninstalled. Steam DLLs restored."
}

# --- Main ---

Write-Host ""
Write-Host "  +-------------------------------+" -ForegroundColor Cyan
Write-Host "  |     JBN - Jailbreak Network   |" -ForegroundColor Cyan
Write-Host "  +-------------------------------+" -ForegroundColor Cyan
Write-Host ""

if ($Uninstall) {
    Uninstall-JBN
} elseif ($PS5Uninstall) {
    Uninstall-PS5 -IP $PS5UninstallIP
} elseif ($PS5) {
    Install-PS5 -IP $PS5
} else {
    Install-JBN
    Install-SteamHooks
    Add-ToPath
    New-Shortcuts

    Write-Host ""
    Write-Ok "JBN installed successfully!"
    Write-Host ""
    Write-Host "  Start the daemon:  jbn-daemon"
    Write-Host "  Companion app:     jbn-pc"
    Write-Host "  Uninstall:         .\install.ps1 -Uninstall"
    Write-Host ""
    Write-Host "  Launch a supported game through Steam - JBN hooks automatically."
    Write-Host ""
}
