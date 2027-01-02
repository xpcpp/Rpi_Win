# Runs on the windows-11-arm runner (testsigning already on). Same steps as on the Pi,
# and on a hang it takes a live kernel dump and prints the blocked stacks.
$ErrorActionPreference = 'Continue'
$svc = 'HKLM:\SYSTEM\CurrentControlSet\Services\rpiwifi'
New-Item -ItemType Directory out -Force | Out-Null
$log = "$PWD\out\result.txt"
function L($m) { $line = "$(Get-Date -Format HH:mm:ss) $m"; Write-Host $line; Add-Content $log $line }

Add-Type -TypeDefinition @'
using System; using System.IO; using System.Text; using System.Diagnostics; using System.Runtime.InteropServices; using System.ComponentModel;
public static class T {
  [StructLayout(LayoutKind.Sequential)] public struct DI { public uint cb; public Guid cls; public uint inst; public IntPtr res; }
  [DllImport("setupapi.dll", SetLastError=true)] static extern IntPtr SetupDiCreateDeviceInfoList(ref Guid g, IntPtr h);
  [DllImport("setupapi.dll", CharSet=CharSet.Unicode, SetLastError=true)] static extern bool SetupDiCreateDeviceInfoW(IntPtr s, string name, ref Guid g, string desc, IntPtr h, uint flags, ref DI d);
  [DllImport("setupapi.dll", SetLastError=true)] static extern bool SetupDiSetDeviceRegistryPropertyW(IntPtr s, ref DI d, uint prop, byte[] b, uint n);
  [DllImport("setupapi.dll", SetLastError=true)] static extern bool SetupDiCallClassInstaller(uint dif, IntPtr s, ref DI d);
  [DllImport("setupapi.dll", CharSet=CharSet.Unicode, SetLastError=true)] static extern bool SetupDiGetDeviceInstanceIdW(IntPtr s, ref DI d, StringBuilder id, int n, IntPtr req);
  [DllImport("newdev.dll", CharSet=CharSet.Unicode, SetLastError=true)] static extern bool UpdateDriverForPlugAndPlayDevicesW(IntPtr h, string hwid, string inf, uint flags, out bool reboot);
  static void Must(bool ok) { if (!ok) throw new Win32Exception(Marshal.GetLastWin32Error()); }
  public static string Create() {
    Guid g = new Guid("4d36e972-e325-11ce-bfc1-08002be10318");
    IntPtr s = SetupDiCreateDeviceInfoList(ref g, IntPtr.Zero);
    DI d = new DI(); d.cb = (uint)Marshal.SizeOf(typeof(DI));
    Must(SetupDiCreateDeviceInfoW(s, "NET", ref g, null, IntPtr.Zero, 1, ref d));
    byte[] hw = Encoding.Unicode.GetBytes("ROOT\\RPIWIFI\0\0");
    Must(SetupDiSetDeviceRegistryPropertyW(s, ref d, 1, hw, (uint)hw.Length));
    Must(SetupDiCallClassInstaller(0x19, s, ref d));
    StringBuilder id = new StringBuilder(260);
    Must(SetupDiGetDeviceInstanceIdW(s, ref d, id, 260, IntPtr.Zero));
    return id.ToString();
  }
  public static void Install(string inf) { bool r; Must(UpdateDriverForPlugAndPlayDevicesW(IntPtr.Zero, "ROOT\\RPIWIFI", inf, 1, out r)); }

  [StructLayout(LayoutKind.Sequential)] struct LiveDump { public uint Version, Code; public IntPtr P1, P2, P3, P4, File, Cancel; public uint Flags, AddPages; }
  [DllImport("ntdll.dll")] static extern int NtSystemDebugControl(int cmd, ref LiveDump i, int n, IntPtr o, int on, out int ret);
  public static int Dump(string path) {
    Process.EnterDebugMode();
    using (FileStream f = new FileStream(path, FileMode.Create, FileAccess.ReadWrite)) {
      LiveDump c = new LiveDump(); c.Version = 1; c.Code = 0x161; c.File = f.SafeFileHandle.DangerousGetHandle();
      int len; return NtSystemDebugControl(37, ref c, Marshal.SizeOf(c), IntPtr.Zero, 0, out len);
    }
  }
}
'@

function Crumbs { (Get-ItemProperty "$svc\Crumbs" -ErrorAction SilentlyContinue | Select-Object * -ExcludeProperty PS* | Format-List | Out-String).Trim() }

function Analyze($why) {
  L "HANG: $why. Taking live kernel dump"
  L "crumbs:`n$(Crumbs)"
  $st = [T]::Dump("$PWD\live.dmp"); L ('live dump status 0x{0:x8}, {1} MB' -f $st, [int]((Get-Item live.dmp).Length / 1MB))
  $cdb = Get-ChildItem "${env:ProgramFiles(x86)}\Windows Kits\10\Debuggers" -Recurse -Filter cdb.exe -ErrorAction SilentlyContinue | Where-Object FullName -match '\\arm64\\' | Select-Object -First 1
  if (-not $cdb) {
    Invoke-WebRequest 'https://go.microsoft.com/fwlink/?linkid=2338977' -OutFile sdk.exe
    Start-Process .\sdk.exe -Wait -ArgumentList '/quiet','/norestart','/features','OptionId.WindowsDesktopDebuggers'
    $cdb = Get-ChildItem "${env:ProgramFiles(x86)}\Windows Kits\10\Debuggers" -Recurse -Filter cdb.exe | Where-Object FullName -match '\\arm64\\' | Select-Object -First 1
  }
  if (-not $cdb) { L 'no cdb'; return }
  $cmds = '.reload /f; .echo ==PNPUTIL; !process 0 17 pnputil.exe; .echo ==RPIWIFI; !stacks 2 rpiwifi; .echo ==WIFICX; !stacks 2 WifiCx; .echo ==NETCX; !stacks 2 NetAdapterCx; .echo ==NDIS; !stacks 2 ndis; .echo ==PNP; !stacks 2 nt!Pnp; .echo ==NWIFI; !stacks 2 nwifi; .echo ==OID; .load ndiskd; !ndiskd.oid; .echo ==ADAPTER; !ndiskd.netadapter; .echo ==WDFLOG; .load wdfkd; !wdfkd.wdflogdump rpiwifi; .echo ==CXLOG; !wdfkd.wdflogdump WifiCx; .echo ==NXLOG; !wdfkd.wdflogdump NetAdapterCx; .echo ==END; q'
  & $cdb.FullName -z live.dmp -y 'srv*C:\sym*https://msdl.microsoft.com/download/symbols' -c $cmds -logo out\cdb.txt | Out-Null
  L "cdb lines: $((Get-Content out\cdb.txt).Count)"
}

# Run a command with a deadline; a miss means the kernel did not let go.
function Step($name, $file, $argList, $seconds) {
  L "$name start"
  $p = Start-Process $file -ArgumentList $argList -PassThru -NoNewWindow -RedirectStandardOutput "out\$name.log"
  if (-not $p.WaitForExit($seconds * 1000)) { Analyze "$name did not finish in $seconds s"; return $false }
  L "$name done: $((Get-Content "out\$name.log" -ErrorAction SilentlyContinue) -join ' | ')"
  return $true
}

Invoke-WebRequest https://github.com/$env:GITHUB_REPOSITORY/releases/download/ci-latest/bcm2836sdhc-arm64.zip -OutFile p.zip
Expand-Archive p.zip pkg -Force
foreach ($s in 'Root','TrustedPublisher') { Import-Certificate -FilePath pkg\rpi_win_ci_signing.cer -CertStoreLocation "Cert:\LocalMachine\$s" | Out-Null }
$inf = (Resolve-Path pkg\rpiwifi\rpiwifi.inf).Path
# Never test a package that does not match the checked-out source.
$want = (Select-String drivers\rpiwifi\rpiwifi.inf -Pattern '^DriverVer').Line
$got = (Select-String $inf -Pattern '^DriverVer').Line
if ($want -ne $got) { L "RESULT: STALE PACKAGE (source '$want', package '$got')"; exit 1 }
L "os $([Environment]::OSVersion.Version); $((Select-String $inf -Pattern '^DriverVer').Line)"

$dev = [T]::Create()
L "device $dev, install (disarmed)"
try { [T]::Install($inf) } catch { L "install error $_" }
Start-Sleep 10
L "status $((Get-PnpDevice -InstanceId $dev).Status) $((Get-PnpDevice -InstanceId $dev).Problem)"
New-Item "$svc\Parameters" -Force | Out-Null
Set-ItemProperty "$svc\Parameters" Armed 1 -Type DWord

# Names of the WDI message ids seen in the breadcrumbs
Get-ChildItem "${env:ProgramFiles(x86)}\Windows Kits\10\Include" -Recurse -Include *wdi*.h,*wdi*.hpp,*wificx*.h -ErrorAction SilentlyContinue |
  Where-Object Name -eq 'dot11wificxintf.h' | Select-Object -First 1 | Select-String -Pattern '^#define\s+WDI_(TASK|SET|GET|ABORT)\w*\s+\d+\s*$' | ForEach-Object { "$($_.Filename):$($_.LineNumber): $($_.Line.Trim())" } | Set-Content out\ids.txt
$ok = Step 'restart-armed' pnputil.exe "/restart-device `"$dev`"" 240
if ($ok) {
  Start-Sleep 30
  L "status $((Get-PnpDevice -InstanceId $dev).Status) $((Get-PnpDevice -InstanceId $dev).Problem)"
  L "crumbs:`n$(Crumbs)"
  L ((Get-NetAdapter -IncludeHidden -ErrorAction SilentlyContinue | Where-Object InterfaceDescription -like '*Raspberry*' | Format-List Name,Status | Out-String).Trim())
  for ($i = 1; $ok -and $i -le 5; $i++) {
    $ok = (Step "disable-$i" pnputil.exe "/disable-device `"$dev`"" 180) -and
          (&{ Set-ItemProperty "$svc\Parameters" Armed 1 -Type DWord; $true }) -and
          (Step "enable-$i" pnputil.exe "/enable-device `"$dev`"" 180)
    if ($ok) { Start-Sleep 15; Set-ItemProperty "$svc\Parameters" Armed 1 -Type DWord; $ok = Step "restart-$i" pnputil.exe "/restart-device `"$dev`"" 180 }
    if ($ok) { Start-Sleep 15; L "cycle $i status $((Get-PnpDevice -InstanceId $dev).Status) $((Get-PnpDevice -InstanceId $dev).Problem)" }
    # The arm is one-shot: re-arm so the next cycle exercises WiFiCx again.
    Set-ItemProperty "$svc\Parameters" Armed 1 -Type DWord
  }
  if ($ok) { $ok = Step 'remove' pnputil.exe "/remove-device `"$dev`"" 240 }
}
L $(if ($ok) { 'RESULT: PASS (no hang)' } else { 'RESULT: HANG' })
