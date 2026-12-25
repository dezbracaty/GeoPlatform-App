param(
    [Parameter(Mandatory = $true)][string]$Compiler,
    [Parameter(Mandatory = $true)][string]$CompilerVersion,
    [string]$GeneratorInstance,
    [string]$OverridePath
)

$ErrorActionPreference = 'Stop'
[Console]::OutputEncoding = [Text.UTF8Encoding]::new($false)

$compilerPath = $Compiler.Replace('/', '\')
$compilerInstance = $null
$compilerToolset = [version]$CompilerVersion
# MSVC reports compiler 19.x for runtime 14.x. Prefer the full toolset version
# in the installation path: cl.exe and the redistributable have separate revisions.
$minimum = [version]::new(14, $compilerToolset.Minor)
if ($compilerPath -match '^(?<instance>.+)\\VC\\Tools\\MSVC\\(?<toolset>[^\\]+)\\') {
    $compilerInstance = $Matches.instance
    $directoryVersion = $null
    if ([version]::TryParse($Matches.toolset, [ref]$directoryVersion)) {
        $minimum = [version]::new(14, $directoryVersion.Minor, [Math]::Max(0, $directoryVersion.Build))
    }
}

function Get-RedistVersion([IO.FileInfo]$File) {
    $info = $File.VersionInfo
    # The x64 package itself uses an x86 bootstrapper. Its version resource
    # identifies the architecture of the payload.
    if ($info.OriginalFilename -eq 'vc_redist.x64.exe' -and $info.FileMajorPart -eq 14) {
        [version]::new($info.FileMajorPart, $info.FileMinorPart, $info.FileBuildPart, $info.FilePrivatePart)
    }
}

try {
    if ($OverridePath) {
        $file = Get-Item -LiteralPath $OverridePath -ErrorAction SilentlyContinue
        if ($file -isnot [IO.FileInfo]) {
            throw "GEOPLATFORM_VC_REDIST_X64 does not name an existing file: $OverridePath"
        }
        $version = Get-RedistVersion $file
        if (!$version -or $version -lt $minimum) {
            throw "GEOPLATFORM_VC_REDIST_X64 must be a Microsoft Visual C++ v14 x64 Redistributable of version $minimum or newer: $OverridePath"
        }
        [Console]::WriteLine($file.FullName)
        exit 0
    }

    $searched = [Collections.Generic.List[string]]::new()
    function Find-RedistInInstances($Instances) {
        $candidates = foreach ($instance in $Instances) {
            if (!$instance -or ![IO.Path]::IsPathRooted($instance)) { continue }
            $root = Join-Path $instance 'VC\Redist\MSVC'
            if ($searched.Contains($root)) { continue }
            $searched.Add($root)
            if (!(Test-Path -LiteralPath $root -PathType Container)) { continue }
            foreach ($directory in Get-ChildItem -LiteralPath $root -Directory) {
                $file = Get-Item -LiteralPath (Join-Path $directory.FullName 'vc_redist.x64.exe') -ErrorAction SilentlyContinue
                if ($file -isnot [IO.FileInfo]) { continue }
                $version = Get-RedistVersion $file
                if ($version -and $version -ge $minimum) {
                    [pscustomobject]@{
                        Path = $file.FullName
                        Version = $version
                        SameToolset = $version.Minor -eq $minimum.Minor
                        VersionedDirectory = $directory.Name -match '^14\.'
                    }
                }
            }
        }
        $candidates | Sort-Object -Property SameToolset, Version, VersionedDirectory -Descending | Select-Object -First 1
    }

    $selectedInstance = ($GeneratorInstance -split ',version=', 2)[0]
    $candidate = Find-RedistInInstances @($compilerInstance)
    if (!$candidate.SameToolset) {
        $selectedCandidate = Find-RedistInInstances @($selectedInstance)
        if (!$candidate -or $selectedCandidate.SameToolset) {
            $candidate = $selectedCandidate
        }
    }
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (!$candidate.SameToolset -and (Test-Path -LiteralPath $vswhere -PathType Leaf)) {
        $instances = & $vswhere -all -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath -utf8
        if ($LASTEXITCODE -eq 0) {
            $discoveredCandidate = Find-RedistInInstances $instances
            if (!$candidate -or $discoveredCandidate.SameToolset) {
                $candidate = $discoveredCandidate
            }
        }
    }
    if (!$candidate) {
        $locations = if ($searched.Count) { $searched -join ', ' } else { '(no Visual Studio instances found)' }
        throw "No v14 x64 Redistributable version $minimum or newer found. Searched: $locations. Visual Studio discovery: $vswhere. Set GEOPLATFORM_VC_REDIST_X64 to the full path of a compatible vc_redist.x64.exe."
    }
    [Console]::WriteLine($candidate.Path)
} catch {
    [Console]::Error.WriteLine($_.Exception.Message)
    exit 1
}
