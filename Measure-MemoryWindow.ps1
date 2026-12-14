# System-wide totals during an observation window. Does not trigger optimization.
param([ValidateRange(1,86400)][int]$Seconds=60)
$ErrorActionPreference='Stop'
function Read-MemoryWindow {
    $disk=Get-CimInstance Win32_PerfRawData_PerfDisk_PhysicalDisk -Filter "Name='_Total'"
    $mem=Get-CimInstance Win32_PerfRawData_PerfOS_Memory
    if (!$disk -or !$mem) {throw 'Windows performance counters unavailable'}
    [pscustomobject]@{Time=Get-Date;Read=$disk.DiskReadBytesPersec;Written=$disk.DiskWriteBytesPersec;Reads=$mem.PageReadsPersec;Pages=$mem.PagesInputPersec}
}
$before=Read-MemoryWindow
Start-Sleep -Seconds $Seconds
$after=Read-MemoryWindow
[pscustomobject]@{
    From=$before.Time
    To=$after.Time
    ReadMiB=[Math]::Round(($after.Read-$before.Read)/1MB,2)
    WrittenMiB=[Math]::Round(($after.Written-$before.Written)/1MB,2)
    HardFaultReadOperations=$after.Reads-$before.Reads
    PagesReadFromDisk=$after.Pages-$before.Pages
}
