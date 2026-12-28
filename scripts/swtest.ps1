# SAFE tester for the rpiwifi WiFiCx driver. The test device is a NON-PERSISTENT software device (SwDeviceCreate):
# it disappears when this process ends or the PC reboots, so a hanging/failed driver can never block the next boot.
# Usage (elevated): powershell -File swtest.ps1 -Tag rt10 -QMode 3 -HoldSec 60
# Log: C:\rpiwin\swtest.log   Stop early: create C:\rpiwin\swtest.stop
param([string]$Tag = 'rt10', [int]$QMode = 0, [int]$HoldSec = 60, [string]$Pkg = 'C:\rpiwin\pkg\x\wifi')
$log = 'C:\rpiwin\swtest.log'; Remove-Item $log, 'C:\rpiwin\swtest.stop' -ErrorAction SilentlyContinue
function L($m) { Add-Content $log ("{0} {1}" -f (Get-Date -Format 'HH:mm:ss'), $m) }
$src = @"
using System; using System.Runtime.InteropServices;
public class SwDev {
  [StructLayout(LayoutKind.Sequential, CharSet=CharSet.Unicode)]
  public struct SW_DEVICE_CREATE_INFO { public uint cbSize; public string pszInstanceId; public IntPtr pszzHardwareIds; public IntPtr pszzCompatibleIds; public IntPtr pContainerId; public uint CapabilityFlags; public string pszDeviceDescription; public string pszDeviceLocation; public IntPtr pSecurityDescriptor; }
  [UnmanagedFunctionPointer(CallingConvention.Winapi, CharSet=CharSet.Unicode)]
  public delegate void CreateCb(IntPtr hSwDevice, int createResult, IntPtr ctx, string instanceId);
  [DllImport("swdevice.dll", CharSet=CharSet.Unicode)] public static extern int SwDeviceCreate(string enumerator, string parent, ref SW_DEVICE_CREATE_INFO info, uint cProps, IntPtr props, CreateCb cb, IntPtr ctx, out IntPtr h);
  [DllImport("swdevice.dll")] public static extern void SwDeviceClose(IntPtr h);
  public static int Result; public static string InstanceId; public static System.Threading.ManualResetEvent Done = new System.Threading.ManualResetEvent(false);
  static CreateCb keep;
  public static IntPtr Create(string hwid, string desc, out int hr) {
    IntPtr hw = Marshal.StringToHGlobalUni(hwid + "\0\0");
    SW_DEVICE_CREATE_INFO i = new SW_DEVICE_CREATE_INFO();
    i.cbSize = (uint)Marshal.SizeOf(typeof(SW_DEVICE_CREATE_INFO)); i.pszInstanceId = "RPIWIFI0"; i.pszzHardwareIds = hw; i.CapabilityFlags = 0x2 | 0x4 /* Removable | SilentInstall */ | 0x8 /* NoDisplayInUI */;
    i.pszDeviceDescription = desc;
    keep = delegate(IntPtr h, int r, IntPtr c, string id) { Result = r; InstanceId = id; Done.Set(); };
    IntPtr hDev; hr = SwDeviceCreate("RPIWIFI", "HTREE\\ROOT\\0", ref i, 0, IntPtr.Zero, keep, IntPtr.Zero, out hDev);
    return hDev;
  }
}
"@
Add-Type -TypeDefinition $src
try {
  $inf = "$Pkg\$Tag\rpiwifi$Tag.inf"
  if (-not (Test-Path $inf)) { L "INF not found: $inf"; return }
  $svc = "HKLM:\SYSTEM\CurrentControlSet\Services\rpiwifi$Tag"
  New-Item "$svc\Parameters" -Force | Out-Null
  Set-ItemProperty "$svc\Parameters" -Name QMode -Value $QMode -Type DWord
  Remove-Item "$svc\Crumbs" -Recurse -Force -ErrorAction SilentlyContinue
  L ("add driver package: " + ((pnputil /add-driver $inf | Out-String) -replace '\s+', ' '))
  $hwid = 'RPIWIFI\SWTEST' + $Tag.ToUpper()
  L "creating software device $hwid (QMode=$QMode)"
  $hr = 0; $h = [SwDev]::Create($hwid, "rpiwifi $Tag test", [ref]$hr)
  L ("SwDeviceCreate hr=0x{0:X8}" -f $hr)
  if ($hr -ne 0) { return }
  [void][SwDev]::Done.WaitOne(30000)
  L ("device created result=0x{0:X8} id={1}" -f [SwDev]::Result, [SwDev]::InstanceId)
  $end = (Get-Date).AddSeconds($HoldSec)
  while ((Get-Date) -lt $end -and -not (Test-Path 'C:\rpiwin\swtest.stop')) {
    Start-Sleep 5
    $c = Get-ItemProperty "$svc\Crumbs" -ErrorAction SilentlyContinue
    if ($c) { L ("crumbs: NetAdapterCreate={0:X8} Start={1:X8} TxQ={2:X8} RxQ={3:X8} QMode={4}" -f [uint32]$c.E_NetAdapterCreate, [uint32]$c.E_NetAdapterStart, [uint32]$c.F_TxQueueCreate, [uint32]$c.F_RxQueueCreate, $c.G_QMode) }
  }
  $c = Get-ItemProperty "$svc\Crumbs" -ErrorAction SilentlyContinue
  if ($c) { $c.PSObject.Properties | Where-Object { $_.Name -notmatch '^PS' } | Sort-Object Name | ForEach-Object { L ('  {0,-26} = 0x{1:X8}' -f $_.Name, [uint32]$_.Value) } }
} catch { L ('ERROR: ' + $_.Exception.GetType().Name + ': ' + $_.Exception.Message) } finally {
  if ($h -and $h -ne [IntPtr]::Zero) { L 'closing software device (removal)'; [SwDev]::SwDeviceClose($h); L 'closed' }
  L 'DONE'
}
