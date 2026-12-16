# Windows PowerShell 5.1 and PowerShell 7. Read only. One sample per request.
[CmdletBinding()]
param(
    [ValidateRange(1, 100)] [int] $Top = 8,
    [switch] $Interactive,
    [switch] $PassThru
)

$ErrorActionPreference = 'Stop'

function Get-AtriumAppSnapshot {
    $os = Get-CimInstance Win32_OperatingSystem -Property TotalVisibleMemorySize
    $memory = Get-CimInstance Win32_PerfRawData_PerfOS_Memory -Property AvailableMBytes,CommittedBytes,CommitLimit
    $processes = Get-CimInstance Win32_PerfRawData_PerfProc_Process -Property Name,IDProcess,CreatingProcessID,ElapsedTime,PrivateBytes,WorkingSetPrivate
    $byId = @{}
    $groups = @{}
    $compression = 0
    foreach ($p in $processes) {
        if (!$p.IDProcess) { continue }
        $byId[[int]$p.IDProcess] = $p
    }

    # Only specific helpers follow their parent. Never roll an entire shell or
    # launcher tree up into one app. Raw ElapsedTime is the process start tick.
    $helpers = @('msedgewebview2', 'language_server', 'language_server_windows_x64',
                 'steamwebhelper', 'WeChatAppEx', 'crashpad_handler', 'node', 'codex')
    $boundary = @('explorer', 'services', 'sihost', 'wininit', 'System', 'cmd', 'pwsh',
                  'powershell', 'svchost', 'WindowsTerminal', 'conhost', 'taskhostw')
    foreach ($p in $byId.Values) {
        if ($p.IDProcess -eq $PID) { continue }
        $name = $p.Name -replace '#\d+$', ''
        if ($name -eq 'Memory Compression') {
            $compression += $p.WorkingSetPrivate
            continue
        }
        $parentId = [int]$p.CreatingProcessID
        $born = $p.ElapsedTime
        for ($level = 0; $level -lt 12 -and $helpers -contains $name; ++$level) {
            $parent = $byId[$parentId]
            if (!$parent -or $parent.ElapsedTime -gt $born) { break }
            $ownerName = $parent.Name -replace '#\d+$', ''
            if ($boundary -contains $ownerName) { break }
            $name = $ownerName
            $parentId = [int]$parent.CreatingProcessID
            $born = $parent.ElapsedTime
        }
        if ($name -eq 'vmmemWSL') { $name = 'WSL 2 (vmmemWSL)' }
        if ($name -in @('com.docker.backend','com.docker.build','com.docker.proxy')) { $name = 'Docker Desktop' }
        if (!$groups.ContainsKey($name)) {
            $groups[$name] = [pscustomobject]@{ App = $name; Count = 0; PrivateRamMiB = 0.0; CommitMiB = 0.0 }
        }
        $row = $groups[$name]
        $row.Count++
        $row.PrivateRamMiB += $p.WorkingSetPrivate / 1MB
        $row.CommitMiB += $p.PrivateBytes / 1MB
    }
    foreach ($row in $groups.Values) {
        $row.PrivateRamMiB = [math]::Round($row.PrivateRamMiB, 1)
        $row.CommitMiB = [math]::Round($row.CommitMiB, 1)
    }
    [pscustomobject]@{
        Time = Get-Date -Format 'yyyy-MM-dd HH:mm:ss'
        VisibleRamMiB = [math]::Round($os.TotalVisibleMemorySize / 1024)
        AvailableMiB = $memory.AvailableMBytes
        CompressionMiB = [math]::Round($compression / 1MB)
        CommittedMiB = [math]::Round($memory.CommittedBytes / 1MB)
        LimitMiB = [math]::Round($memory.CommitLimit / 1MB)
        Apps = @($groups.Values | Sort-Object PrivateRamMiB -Descending)
    }
}

do {
    $sample = Get-AtriumAppSnapshot
    if ($PassThru) { return $sample }
    if ($Interactive -and ![Console]::IsOutputRedirected) { Clear-Host }
    Write-Host ("应用内存快照    {0}" -f $sample.Time) -ForegroundColor Cyan
    Write-Host ("可用内存 {0:N1} / {1:N1} GiB    系统已提交 {2:N1} / {3:N1} GiB" -f ($sample.AvailableMiB/1024), ($sample.VisibleRamMiB/1024), ($sample.CommittedMiB/1024), ($sample.LimitMiB/1024))
    Write-Host ("系统压缩内存单列，当前占用约 {0:N0} MiB。" -f $sample.CompressionMiB)
    Write-Host "同名进程与能识别归属的辅助进程已合并。两列内存有重叠，不能相加。"
    foreach ($sortKey in @('PrivateRamMiB', 'CommitMiB')) {
        $heading = if ($sortKey -eq 'PrivateRamMiB') { '按独占物理内存排序' } else { '按私有提交量排序' }
        Write-Host $heading -ForegroundColor Cyan
        $sample.Apps | Sort-Object $sortKey -Descending | Select-Object -First $Top |
            Format-Table @{n='软件或进程';e={$_.App};width=32}, @{n='进程数';e={$_.Count};width=8},
                         @{n='独占内存 MiB';e={$_.PrivateRamMiB};width=16}, @{n='已提交 MiB';e={$_.CommitMiB};width=16} | Out-Host
    }
    if (!$Interactive) { break }
    $choice = Read-Host '输入 R 重新采样，直接回车退出'
} while ($choice -eq 'r')
