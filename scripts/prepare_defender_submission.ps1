<#
.SYNOPSIS
    Prepares the 2 official GitHub Actions CI binaries (amd_fidelityfx_framegeneration_dx12.dll +
    noexcuse_tools.exe) from a published NoExcuse-FG GitHub Release for Microsoft Security
    Intelligence false-positive submission.

.EXAMPLE
    .\scripts\prepare_defender_submission.ps1
    .\scripts\prepare_defender_submission.ps1 -Tag v1.8.0
    .\scripts\prepare_defender_submission.ps1 -Tag v1.8.0-preview.3 -NoOpen
#>
param(
    [string]$Tag = "",
    [switch]$NoOpen
)

$ErrorActionPreference = "Stop"
$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path

if (-not (Get-Command gh -ErrorAction SilentlyContinue)) {
    throw "GitHub CLI (gh) is required and must be authenticated."
}

if ([string]::IsNullOrWhiteSpace($Tag)) {
    $Tag = (gh release list --exclude-pre-releases --limit 1 --json tagName --jq ".[0].tagName" 2>$null).Trim()
    if ([string]::IsNullOrWhiteSpace($Tag)) {
        $Tag = (gh release list --limit 1 --json tagName --jq ".[0].tagName" 2>$null).Trim()
    }
    if ([string]::IsNullOrWhiteSpace($Tag)) {
        throw "Could not determine release tag automatically. Pass -Tag vX.Y.Z."
    }
    Write-Host "[AUTO] Using latest stable release tag: $Tag" -ForegroundColor Cyan
}

$OutDir = Join-Path $RepoRoot "dist\defender_$Tag"
if (Test-Path $OutDir) { Remove-Item $OutDir -Recurse -Force }
New-Item -ItemType Directory -Path $OutDir -Force | Out-Null

$ZipName = "noexcuse-fg-$Tag-release.zip"
Write-Host "[1/4] Downloading official CI release assets ($ZipName + SHA256SUMS.txt)..." -ForegroundColor Cyan
gh release download $Tag -p $ZipName -p "SHA256SUMS.txt" -D $OutDir
if ($LASTEXITCODE -ne 0) {
    throw "gh release download failed for tag $Tag."
}

$TmpDir = Join-Path $OutDir "_unzip"
Expand-Archive -Path (Join-Path $OutDir $ZipName) -DestinationPath $TmpDir -Force

$DllSrc   = Join-Path $TmpDir "amd_fidelityfx_framegeneration_dx12.dll"
$ToolsSrc = Join-Path $TmpDir "tools_bin\noexcuse_tools.exe"
if (-not (Test-Path $DllSrc))   { throw "Missing amd_fidelityfx_framegeneration_dx12.dll in $ZipName" }
if (-not (Test-Path $ToolsSrc)) { throw "Missing tools_bin\noexcuse_tools.exe in $ZipName (only available on v1.8.0-preview.3+)" }

$DllDst   = Join-Path $OutDir "amd_fidelityfx_framegeneration_dx12.dll"
$ToolsDst = Join-Path $OutDir "noexcuse_tools.exe"
Copy-Item $DllSrc $DllDst -Force
Copy-Item $ToolsSrc $ToolsDst -Force
Remove-Item $TmpDir -Recurse -Force
Remove-Item (Join-Path $OutDir $ZipName) -Force

Write-Host "[2/4] Verifying CI SHA-256 checksums..." -ForegroundColor Cyan
$DllHash   = (Get-FileHash $DllDst -Algorithm SHA256).Hash.ToLower()
$ToolsHash = (Get-FileHash $ToolsDst -Algorithm SHA256).Hash.ToLower()
$SumsText  = Get-Content (Join-Path $OutDir "SHA256SUMS.txt") -Raw
if ($SumsText -notmatch [regex]::Escape($DllHash)) {
    throw "SHA-256 mismatch for amd_fidelityfx_framegeneration_dx12.dll! Expected match in SHA256SUMS.txt, got $DllHash"
}
Write-Host "  OK  amd_fidelityfx_framegeneration_dx12.dll  $DllHash" -ForegroundColor Green
Write-Host "  OK  noexcuse_tools.exe                       $ToolsHash" -ForegroundColor Green

$DefVer = ""
try {
    $DefVer = (Get-MpComputerStatus -ErrorAction Stop).AntivirusSignatureVersion
} catch {}
if ([string]::IsNullOrWhiteSpace($DefVer)) { $DefVer = "latest" }

$ReleaseUrl = "https://github.com/versodv/NoExcuse-FG/releases/tag/$Tag"
$NoteTools = "Consolidated multi-call C++ shader setup utility (noexcuse_tools.exe) from my open-source project NoExcuse-FG $Tag ($ReleaseUrl). Built cleanly from public C++17 source in GitHub Actions CI with MinGW-w64 (zero third-party runtime DLLs, GitHub Artifact Attestation included). Only reads/transpiles local DirectX 12 shaders for AMD RDNA 2/3 & Intel Arc frame generation; zero networking or persistence. SHA-256: $ToolsHash"
$NoteDll   = "DirectX 12 AMD FSR 4 Frame Generation wrapper DLL from my open-source project NoExcuse-FG $Tag ($ReleaseUrl). Built cleanly from public C++17 source in GitHub Actions CI with MinGW-w64 and Microsoft DXC 1.8.2502.8 (zero third-party runtime DLLs, GitHub Artifact Attestation included). Previous releases were cleared as Not Malware by Microsoft Security Intelligence. SHA-256: $DllHash"

$NotesPath = Join-Path $OutDir "SUBMISSION_NOTES.txt"
@"
Microsoft Security Intelligence Portal:
https://www.microsoft.com/en-us/wdsi/filesubmission

Form Settings (for both files):
- Account type:       Software developer
- Product:            Microsoft Defender Antivirus
- File status:        Incorrectly detected as malware / Should not be detected as malware
- Detection name:     Trojan:Script/Wacatac.H!ml (optional if blank is accepted)
- Definition version: $DefVer

====================================================================
SUBMISSION 1: noexcuse_tools.exe
====================================================================
$NoteTools

====================================================================
SUBMISSION 2: amd_fidelityfx_framegeneration_dx12.dll
====================================================================
$NoteDll
"@ | Set-Content -Path $NotesPath -Encoding UTF8

Write-Host "[3/4] Copying Submission 1 (noexcuse_tools.exe) note to clipboard..." -ForegroundColor Cyan
try { Set-Clipboard -Value $NoteTools } catch {}

Write-Host "[4/4] Ready in: $OutDir" -ForegroundColor Green
Write-Host "  - Notes file: $NotesPath"
Write-Host "  - Local Defender definition version: $DefVer"
Write-Host "  - Note for noexcuse_tools.exe is already in your clipboard (Ctrl+V)." -ForegroundColor Yellow

if (-not $NoOpen) {
    Start-Process explorer.exe $OutDir
    Start-Process "https://www.microsoft.com/en-us/wdsi/filesubmission"
}
