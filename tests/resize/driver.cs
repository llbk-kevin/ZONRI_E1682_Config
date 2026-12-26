// Built by Windows PowerShell Add-Type. Only the benchmark window is driven.
// Manual mode observes a real user drag. It never sends global input.
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Runtime.InteropServices;
using System.Threading;

public static class ResizeBench {
    [StructLayout(LayoutKind.Sequential)] struct Rect { public int left,top,right,bottom; }
    [StructLayout(LayoutKind.Sequential)] struct Point { public int x,y; }
    [StructLayout(LayoutKind.Sequential)] struct Gui {
        public uint size,flags;
        public IntPtr active,focus,capture,menu,move,caret;
        public Rect caretRect;
    }
    [DllImport("user32.dll")] static extern bool GetGUIThreadInfo(uint thread,ref Gui info);
    [DllImport("user32.dll")] static extern bool GetWindowRect(IntPtr h,out Rect r);
    [DllImport("user32.dll")] static extern uint GetDpiForWindow(IntPtr h);
    [DllImport("user32.dll")] static extern int GetSystemMetrics(int index);
    [DllImport("user32.dll")] static extern bool SetWindowPos(IntPtr h,IntPtr z,int x,int y,int w,int v,uint flags);
    [DllImport("user32.dll")] static extern IntPtr SetThreadDpiAwarenessContext(IntPtr v);
    [DllImport("user32.dll")] static extern IntPtr SendMessageW(IntPtr h,uint m,IntPtr w,IntPtr l);
    [DllImport("user32.dll")] static extern IntPtr GetDlgItem(IntPtr h,int id);
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr h,out uint process);
    [DllImport("user32.dll")] static extern IntPtr WindowFromPoint(Point p);
    [DllImport("user32.dll")] static extern IntPtr GetAncestor(IntPtr h,uint flags);
    [DllImport("user32.dll")] static extern bool GetCursorPos(out Point p);
    [DllImport("user32.dll",CharSet=CharSet.Unicode)] static extern IntPtr CreateWindowExW(
        uint ex,string cls,string caption,uint style,int x,int y,int w,int v,IntPtr parent,IntPtr menu,IntPtr inst,IntPtr param);
    [DllImport("user32.dll")] static extern bool DestroyWindow(IntPtr h);
    [DllImport("user32.dll")] static extern bool UpdateWindow(IntPtr h);
    [DllImport("dwmapi.dll")] static extern int DwmFlush();
    [DllImport("gdi32.dll")] static extern IntPtr CreateRectRgn(int l,int t,int r,int b);
    [DllImport("gdi32.dll")] static extern bool DeleteObject(IntPtr h);
    [DllImport("user32.dll")] static extern int GetWindowRgn(IntPtr w,IntPtr r);

    delegate IntPtr WindowProc(IntPtr h,uint m,IntPtr w,IntPtr l);
    [StructLayout(LayoutKind.Sequential,CharSet=CharSet.Unicode)] struct WindowClass {
        public uint style; public WindowProc proc; public int classExtra,windowExtra;
        public IntPtr instance,icon,cursor,background;
        public string menu,name;
    }
    static readonly WindowProc backdropProc = DefWindowProcW;
    static IntPtr backdropBrush;
    [DllImport("user32.dll",CharSet=CharSet.Unicode)] static extern ushort RegisterClassW(ref WindowClass wnd);
    [DllImport("user32.dll")] static extern IntPtr DefWindowProcW(IntPtr h,uint m,IntPtr w,IntPtr l);
    [DllImport("kernel32.dll",CharSet=CharSet.Unicode)] static extern IntPtr GetModuleHandleW(string name);
    [DllImport("gdi32.dll")] static extern IntPtr CreateSolidBrush(uint color);

    const int X=24, Y=30;
    static IntPtr Backdrop(int width) {
        var inst=GetModuleHandleW(null);
        const string name="E1682ResizeBackdrop";
        if(backdropBrush==IntPtr.Zero) {
            backdropBrush=CreateSolidBrush(0x292019);
            var cls=new WindowClass{proc=backdropProc,instance=inst,background=backdropBrush,name=name};
            if(RegisterClassW(ref cls)==0) throw new Exception("Cannot register backdrop");
        }
        return CreateWindowExW(0x08000088,name,"",0x90000000u,X,Y,width,1220,IntPtr.Zero,IntPtr.Zero,inst,IntPtr.Zero);
    }
    static int[] Range(string profile) {
        if (profile=="Full") return new[]{1470,985,180,110};
        if (profile=="Partial") return new[]{975,795,85,53};
        if (profile=="Narrow") return new[]{485,680,65,60};
        if (profile=="Mixed") return new[]{1030,710,255,150};
        throw new ArgumentException("Unknown profile");
    }
    public static int Span(string profile) {
        var context=SetThreadDpiAwarenessContext((IntPtr)(-4));
        try {
            int span=Math.Min(GetSystemMetrics(0)-X,1750);
            var range=Range(profile);
            if (span < range[0]+range[2]+72)
                throw new Exception("Primary monitor too narrow. Choose a smaller profile.");
            return span;
        } finally {SetThreadDpiAwarenessContext(context);}
    }
    public static uint ThreadId(IntPtr window) {
        uint process;
        return GetWindowThreadProcessId(window,out process);
    }
    static bool Dragging(IntPtr window) {
        var info=new Gui{size=(uint)Marshal.SizeOf(typeof(Gui))};
        return GetGUIThreadInfo(ThreadId(window),ref info) && (info.flags&2)!=0 && info.move==window;
    }
    static long Tick() {return Stopwatch.GetTimestamp();}
    static double Ms(long a,long b) {return 1000.0*(b-a)/Stopwatch.Frequency;}
    static long Wait(long target) {
        long t=Tick();
        if(t<target) Thread.Sleep(Math.Max(1,(int)Ms(t,target)));
        return Tick();
    }
    public static void Run(IntPtr h,string profile,string mode,string output,bool manual,bool trace) {
        var samples=new List<string>(1500);
        var requests=new List<string>(750);
        var range=Range(profile);
        int span=Span(profile);
        var context=SetThreadDpiAwarenessContext((IntPtr)(-4));
        IntPtr backdrop=IntPtr.Zero;
        bool active=true,loop=false;
        Thread sampler=null;
        long start=0,release=0,stable=0;
        try {
            backdrop=Backdrop(span);
            if(backdrop==IntPtr.Zero) throw new Exception("Cannot create backdrop");
            UpdateWindow(backdrop);
            if (!SetWindowPos(h,(IntPtr)(-1),X,Y,range[0],range[1],0x10) ||
                !SetWindowPos(backdrop,h,0,0,0,0,0x13))
                throw new Exception("Cannot place test window above backdrop");
            DwmFlush();
            if(GetAncestor(WindowFromPoint(new Point{x=X+120,y=Y+90}),2)!=h)
                throw new Exception("Test window is obstructed");
            uint dpi=GetDpiForWindow(h);
            if(trace && SendMessageW(h,0x80C1,IntPtr.Zero,IntPtr.Zero)==IntPtr.Zero)
                throw new Exception("UI profiler not installed");
            if(manual) {
                var until=Tick()+Stopwatch.Frequency*15;
                while(!Dragging(h)) {
                    if(Tick()>until) throw new Exception("No user drag in the first 15 seconds");
                    Thread.Sleep(15);
                }
            } else {
                SendMessageW(h,0x231,IntPtr.Zero,IntPtr.Zero); // WM_ENTERSIZEMOVE
                loop=true;
            }
            start=Tick();
            sampler=new Thread(()=>{
                SetThreadDpiAwarenessContext((IntPtr)(-4));
                for(long next=start;Volatile.Read(ref active);next+=Stopwatch.Frequency/120) {
                    long t=Wait(next);
                    if(Ms(next,t)>20) next=t;
                    Rect r;
                    if(GetWindowRect(h,out r)) samples.Add(t+","+Tick()+","+r.right+","+r.bottom);
                }
            });
            sampler.IsBackground=true;
            sampler.Start();
            if(manual) {
                while(Dragging(h) && Ms(start,Tick())<25000) {
                    Point p;
                    long t=Tick();
                    if(GetCursorPos(out p)) requests.Add(t+","+Tick()+","+p.x+","+p.y);
                    Thread.Sleep(8);
                }
                if(Dragging(h)) throw new Exception("Release the sizing handle within 25 seconds");
            } else {
                for(int step=0;step<630;++step) {
                    long t=Wait(start+step*Stopwatch.Frequency/60);
                    double seconds=Ms(start,t)/1000;
                    if(seconds>=10.5) break;
                    int w=(int)(range[0]+range[2]*Math.Sin(seconds*6.283/(seconds<5?2.5:1.1)));
                    int v=(int)(range[1]+range[3]*Math.Sin(seconds*6.283/(seconds<5?2.3:1.0)));
                    bool ok=trace ? SendMessageW(h,0x80C5,(IntPtr)w,(IntPtr)v)!=IntPtr.Zero
                                  : SetWindowPos(h,IntPtr.Zero,X,Y,w,v,0x14);
                    if(!ok) throw new Exception("Size submission failed");
                    requests.Add(t+","+Tick()+","+(X+w)+","+(Y+v));
                    step=Math.Max(step,(int)(Ms(start,Tick())*0.06)-1);
                }
            }
            release=Tick();
            if(loop) {SendMessageW(h,0x232,IntPtr.Zero,IntPtr.Zero);loop=false;}
            var combo=GetDlgItem(h,101);
            var region=CreateRectRgn(0,0,0,0);
            try {
                if(region==IntPtr.Zero || combo==IntPtr.Zero) throw new Exception("Missing combo or region");
                for(int tries=0;tries<350;++tries) {
                    if(GetWindowRgn(combo,region)!=1) {stable=Tick();break;}
                    Thread.Sleep(2);
                }
                if(stable==0) throw new Exception("Native controls did not recover");
            } finally {DeleteObject(region);}
            Thread.Sleep(230);
            long ended=Tick();
            if(trace) SendMessageW(h,0x80C4,IntPtr.Zero,IntPtr.Zero);
            Volatile.Write(ref active,false);
            sampler.Join();
            sampler=null;
            File.WriteAllLines(output+".requests.csv",requests);
            File.WriteAllLines(output+".desktop.csv",samples);
            File.WriteAllText(output+".run.csv",string.Join(",",new object[]{Stopwatch.Frequency,start,release,stable,
                ended,dpi,Environment.OSVersion.Version,manual?"Manual":"Submit",profile,mode}));
        } finally {
            if(loop) SendMessageW(h,0x232,IntPtr.Zero,IntPtr.Zero);
            Volatile.Write(ref active,false);
            if(sampler!=null) sampler.Join(2000);
            if(backdrop!=IntPtr.Zero) DestroyWindow(backdrop);
            SetWindowPos(h,(IntPtr)(-2),0,0,0,0,0x13);
            SetThreadDpiAwarenessContext(context);
        }
    }
}
