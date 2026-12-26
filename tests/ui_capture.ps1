param(
    [Parameter(Mandatory=$true)][string]$OutputDirectory,
    [string]$Exe,
    [string]$DeviceIp,
    [ValidateRange(1,65535)][int]$DevicePort = 6000,
    [string]$AdapterIp,
    [switch]$VerifySearchStatus,
    [switch]$CancelVerification
)
$ErrorActionPreference = 'Stop'
if ($CancelVerification -and !$VerifySearchStatus) { throw '-CancelVerification requires -VerifySearchStatus' }
. (Join-Path $PSScriptRoot 'win32.ps1')
$Exe = Resolve-E1682Executable $Exe
Add-Type -AssemblyName System.Drawing
Add-Type -ReferencedAssemblies System.Drawing -TypeDefinition @'
using System;
using System.Drawing;
using System.Drawing.Imaging;
using System.Runtime.InteropServices;

public static class E1682Capture {
    [StructLayout(LayoutKind.Sequential)] public struct R { public int l,t,r,b; }
    [StructLayout(LayoutKind.Sequential)] struct P { public int x,y; }
    [DllImport("user32.dll")] public static extern IntPtr SetThreadDpiAwarenessContext(IntPtr value);
    [DllImport("user32.dll")] static extern bool GetWindowRect(IntPtr h, out R r);
    [DllImport("user32.dll")] static extern bool GetCursorPos(out P p);
    [DllImport("user32.dll")] public static extern uint GetDpiForWindow(IntPtr h);
    [DllImport("user32.dll")] static extern bool PrintWindow(IntPtr h, IntPtr dc, uint flags);
    [DllImport("user32.dll")] static extern bool ShowWindow(IntPtr h,int cmd);
    [DllImport("user32.dll")] static extern bool UpdateWindow(IntPtr h);
    [DllImport("user32.dll")] static extern bool SetWindowPos(IntPtr h,IntPtr z,int x,int y,int w,int height,uint flags);
    [DllImport("user32.dll",CharSet=CharSet.Unicode)] static extern IntPtr CreateWindowExW(uint ex,string cls,string text,uint style,int x,int y,int w,int height,IntPtr parent,IntPtr menu,IntPtr instance,IntPtr param);
    [DllImport("user32.dll")] static extern bool DestroyWindow(IntPtr h);
    [DllImport("dwmapi.dll")] static extern int DwmGetWindowAttribute(IntPtr h,uint attr,out R rect,int size);
    [DllImport("dwmapi.dll")] static extern int DwmFlush();
    [DllImport("dwmapi.dll")] static extern int DwmSetWindowAttribute(IntPtr h,uint attr,ref int value,int size);
    [DllImport("user32.dll")] static extern bool RedrawWindow(IntPtr h,IntPtr r,IntPtr region,uint flags);
    [StructLayout(LayoutKind.Sequential)] struct ScrollInfo {
        public uint size, mask;
        public int min, max;
        public uint page;
        public int position, track;
    }
    [DllImport("user32.dll")] static extern bool GetScrollInfo(IntPtr h, int axis, ref ScrollInfo scroll);
    [DllImport("user32.dll")] static extern IntPtr GetDlgItem(IntPtr h, int id);
    [DllImport("user32.dll")] static extern int GetWindowLong(IntPtr h, int index);
    public static string SearchGeometry(IntPtr h) {
        var geometry = new System.Text.StringBuilder();
        foreach (int id in new int[]{106,112,128,200,201}) {
            var rect = Bounds(GetDlgItem(h,id));
            geometry.AppendFormat("{0},{1},{2},{3};", rect.l,rect.t,rect.r,rect.b);
        }
        geometry.Append(GetWindowLong(h,-16) & 0x00300000);
        foreach (int axis in new int[]{0,1}) {
            var scroll = new ScrollInfo{size=(uint)Marshal.SizeOf(typeof(ScrollInfo)),mask=7};
            GetScrollInfo(h,axis,ref scroll);
            geometry.AppendFormat(":{0},{1},{2},{3}",scroll.min,scroll.max,scroll.page,scroll.position);
        }
        return geometry.ToString();
    }
    public static R Bounds(IntPtr h) { R r; GetWindowRect(h,out r); return r; }
    public static void Reveal(IntPtr h,IntPtr filter) {
        var r=Bounds(h); var f=Bounds(filter); P pointer; GetCursorPos(out pointer);
        int y=r.t;
        if(pointer.y>=f.t-12 && pointer.y<=f.b+12) y+=80;
        int yes=1; DwmSetWindowAttribute(h,3,ref yes,4);
        SetWindowPos(h,IntPtr.Zero,r.l,y,0,0,0x11);
        ShowWindow(h,4); UpdateWindow(h); DwmFlush();
    }
    public static void CoverAndUncover(IntPtr owner,IntPtr first,IntPtr last) {
        var a=Bounds(first); var b=Bounds(last);
        var cover=CreateWindowExW(0x08000080,"STATIC","",0x80000000u,a.l-2,a.t-2,b.r-a.l+4,b.b-a.t+4,owner,IntPtr.Zero,IntPtr.Zero,IntPtr.Zero);
        if(cover==IntPtr.Zero) throw new Exception("Could not create occluding window");
        ShowWindow(cover,4); UpdateWindow(cover); DwmFlush();
        DestroyWindow(cover); UpdateWindow(owner); DwmFlush();
    }
    public static void Save(IntPtr h,string file) {
        RedrawWindow(h,IntPtr.Zero,IntPtr.Zero,0x585);
        DwmFlush();
        var r=Bounds(h);
        using(var b=new Bitmap(r.r-r.l,r.b-r.t,PixelFormat.Format32bppRgb)) {
            using(var g=Graphics.FromImage(b)) {
                IntPtr dc=g.GetHdc();
                try { if(!PrintWindow(h,dc,2)) throw new Exception("PrintWindow failed"); }
                finally { g.ReleaseHdc(dc); }
            }
            R v;
            var crop=new Rectangle(0,0,b.Width,b.Height);
            if(DwmGetWindowAttribute(h,9,out v,Marshal.SizeOf(typeof(R)))==0)
                crop=Rectangle.Intersect(crop,new Rectangle(v.l-r.l,v.t-r.t,v.r-v.l,v.b-v.t));
            using(var visible=b.Clone(crop,PixelFormat.Format24bppRgb)) visible.Save(file,ImageFormat.Png);
        }
    }
    public static void SaveFilter(IntPtr owner,IntPtr filter,string file) {
        var w=Bounds(owner); var r=Bounds(filter);
        using(var surface=new Bitmap(w.r-w.l,w.b-w.t,PixelFormat.Format32bppRgb)) {
            using(var g=Graphics.FromImage(surface)) {
                IntPtr dc=g.GetHdc();
                try { if(!PrintWindow(owner,dc,2)) throw new Exception("Window capture failed"); }
                finally { g.ReleaseHdc(dc); }
            }
            var crop=new Rectangle(r.l-w.l,r.t-w.t-2,r.r-r.l,r.b-r.t+2);
            using(var b=surface.Clone(crop,PixelFormat.Format24bppRgb)) {
                bool visible=false;
                for(int i=1;i<b.Height/3;++i) {
                    if(b.GetPixel(b.Width/2,i).ToArgb()!=b.GetPixel(b.Width/2,0).ToArgb()) {visible=true;break;}
                }
                if(!visible) throw new Exception("Missing filter top edge before pointer input");
                b.Save(file,ImageFormat.Png);
            }
        }
    }
}
'@
$folder = [IO.Directory]::CreateDirectory($OutputDirectory).FullName
$oldContext = [E1682Capture]::SetThreadDpiAwarenessContext([IntPtr](-4))
$launch = @{ FilePath=(Resolve-Path -LiteralPath $Exe).Path; WindowStyle='Hidden'; PassThru=$true }
if (!$VerifySearchStatus) { $launch.ArgumentList='--standard-user' }
$app = Start-Process @launch
$window = [IntPtr]::Zero
try {
    if (!$app.WaitForInputIdle(6000)) { throw 'Startup timed out' }
    Wait-Until { [E1682Smoke]::Find($app.Id) -ne [IntPtr]::Zero } 'Main window missing' 20
    $window = [E1682Smoke]::Find($app.Id)
    Set-TestAdapter $AdapterIp
    Field 103 "$DevicePort"
    $adapter = [E1682Smoke]::GetDlgItem($window,100)
    $scope = [E1682Smoke]::GetDlgItem($window,101)
    [E1682Capture]::Reveal($window,$adapter)
    Start-Sleep -Milliseconds 200
    [E1682Capture]::SaveFilter($window,$adapter,(Join-Path $folder 'adapter-first.png'))
    [E1682Capture]::SaveFilter($window,$scope,(Join-Path $folder 'scope-first.png'))
    [E1682Capture]::Save($window,(Join-Path $folder 'first-frame.png'))
    [E1682Capture]::CoverAndUncover($window,$adapter,$scope)
    [E1682Capture]::SaveFilter($window,$adapter,(Join-Path $folder 'adapter-uncovered.png'))
    [E1682Capture]::SaveFilter($window,$scope,(Join-Path $folder 'scope-uncovered.png'))
    Write-Output ("Captured first and uncovered filter rows at " + [E1682Capture]::GetDpiForWindow($window) + ' DPI')
    if ($VerifySearchStatus) {
        $idleSearch = Text 104
        Click 104
        Wait-Until { (Text 104) -ne $idleSearch -and (Text 131) -match '/ 508' } 'Recommended search did not start'
        $geometry = [E1682Capture]::SearchGeometry($window)
        [E1682Capture]::Save($window,(Join-Path $folder 'search-before-zh.png'))
        Wait-Until { (Text 104) -ne $idleSearch -and (Status-Part 2) -match 'IP' } 'Native verification did not start' 35
        if ((Text 131) -notmatch '508 / 508' -or $geometry -ne [E1682Capture]::SearchGeometry($window)) {
            throw 'Native verification changed the search geometry or candidate count'
        }
        [E1682Capture]::Save($window,(Join-Path $folder 'search-verifying-zh.png'))
        if ($CancelVerification) {
            $runningCount = Text 131
            Click 104
            Wait-Until { (Text 104) -eq $idleSearch -and (Text 131) -ne $runningCount } 'Native verification did not stop' 35
        } else {
            Wait-Until { (Text 104) -eq $idleSearch } 'Native verification did not finish' 35
        }
        if ($geometry -ne [E1682Capture]::SearchGeometry($window)) { throw 'Search completion changed geometry' }
        if ((Status-Part 2) -match 'TCP') { throw "Native search fell back to TCP: $(Status-Part 2)" }
        $suffix = if ($CancelVerification) { 'stopped' } else { 'complete' }
        [E1682Capture]::Save($window,(Join-Path $folder "search-$suffix-zh.png"))
        Write-Output "Stable geometry through native verification and $suffix with $(Text 131)"
    }
    if ($DeviceIp) {
        # Use a settled list for the guide. Keep the live search sequence above for native checks.
        if (!$VerifySearchStatus) { [E1682Smoke]::Select($window,101,1) }
        $idleSearch = Text 104
        Click 104
        Wait-Until { (Find-TestEndpoint $DeviceIp $DevicePort) -ge 0 } 'Target not found' 25
        [E1682Smoke]::ClickResult($window,(Find-TestEndpoint $DeviceIp $DevicePort),$true)
        Wait-Until { (Text 116) -eq $DeviceIp -and (Text 120) -ne '' } 'Board readback failed' 12
        Wait-Until { [E1682Smoke]::IsWindowEnabled([E1682Smoke]::GetDlgItem($window,134)) } 'Board controls not ready'
        Wait-Until { (Text 104) -eq $idleSearch } 'Search did not finish before capture' 45
        Start-Sleep -Milliseconds 200
        [E1682Capture]::Save($window,(Join-Path $folder 'main-zh.png'))
        Click 134
        Wait-Until { [E1682Smoke]::Dialog($app.Id,635).ToInt64() -ne 0 } 'Restore dialog missing'
        $dialog = [E1682Smoke]::Dialog($app.Id,635)
        Wait-Until { [E1682Smoke]::Read($dialog,635) -ne '' } 'Restore initialization'
        Start-Sleep -Milliseconds 180
        [E1682Capture]::Save($dialog,(Join-Path $folder 'restore-zh.png'))
        [void][E1682Smoke]::PostMessage($dialog,0x0112,[IntPtr]0xF060,[IntPtr]::Zero)
        Wait-Until { [E1682Smoke]::Dialog($app.Id,635).ToInt64() -eq 0 } 'Restore did not close'
    }
    Click 503
    Wait-Until { [E1682Smoke]::Dialog($app.Id,632).ToInt64() -ne 0 } 'About dialog missing'
    $dialog = [E1682Smoke]::Dialog($app.Id,632)
    Wait-Until { [E1682Smoke]::Read($dialog,631) -ne '' } 'About initialization'
    Start-Sleep -Milliseconds 180
    [E1682Capture]::Save($dialog,(Join-Path $folder 'about-zh.png'))
    [E1682Smoke]::Click($dialog,1)
    Wait-Until { [E1682Smoke]::Dialog($app.Id,632).ToInt64() -eq 0 } 'About did not close'
} finally {
    if ($window.ToInt64()) { [void][E1682Smoke]::PostMessage($window,0x10,[IntPtr]::Zero,[IntPtr]::Zero) }
    if (!$app.WaitForExit(4000)) { Stop-Process -Id $app.Id }
    $app.Dispose()
    [void][E1682Capture]::SetThreadDpiAwarenessContext($oldContext)
}
