Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
using System.Text;

public static class E1682Smoke {
    public delegate bool WindowCallback(IntPtr window, IntPtr data);
    [DllImport("user32.dll")] public static extern bool EnumWindows(WindowCallback callback, IntPtr data);
    [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr window, out uint processId);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern int GetClassName(IntPtr window, StringBuilder text, int count);
    [DllImport("user32.dll")] public static extern IntPtr GetDlgItem(IntPtr parent, int id);
    [DllImport("user32.dll")] public static extern int GetWindowLong(IntPtr window, int index);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern IntPtr SendMessage(IntPtr window, uint message, IntPtr wparam, StringBuilder text);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern bool PostMessage(IntPtr window, uint message, IntPtr wparam, IntPtr lparam);
    public static IntPtr Find(int process) {
        IntPtr result = IntPtr.Zero;
        EnumWindows(delegate(IntPtr window, IntPtr data) {
            uint owner;
            GetWindowThreadProcessId(window, out owner);
            if (owner != process) return true;
            StringBuilder name = new StringBuilder(80);
            GetClassName(window, name, name.Capacity);
            if (name.ToString() != "E1682ConfigWindow") return true;
            result = window;
            return false;
        }, IntPtr.Zero);
        return result;
    }
    public static string Read(IntPtr parent, int id) {
        StringBuilder text = new StringBuilder(1024);
        SendMessage(GetDlgItem(parent, id), 0x000D, (IntPtr)text.Capacity, text);
        return text.ToString();
    }
    public static void Write(IntPtr parent, int id, string text) {
        SendMessage(GetDlgItem(parent, id), 0x000C, IntPtr.Zero, new StringBuilder(text));
    }
    [DllImport("user32.dll", EntryPoint="SendMessageW")] static extern IntPtr Msg(IntPtr window, uint message, IntPtr wparam, IntPtr lparam);
    public static IntPtr Dialog(int pid,int marker) {
        IntPtr answer=IntPtr.Zero;
        EnumWindows(delegate(IntPtr h,IntPtr d) {
            uint owner; GetWindowThreadProcessId(h,out owner);
            if(owner==pid && GetDlgItem(h,marker)!=IntPtr.Zero) {answer=h;return false;}
            return true;
        },IntPtr.Zero);
        return answer;
    }
    public static int Send(IntPtr parent,int id,uint message,int w,int l) {
        return (int)Msg(id==0?parent:GetDlgItem(parent,id),message,(IntPtr)w,(IntPtr)l);
    }
    public static void Select(IntPtr parent,int id,int item) {
        Send(parent,id,0x014e,item,0);
        PostMessage(parent,0x111,(IntPtr)((1<<16)|id),GetDlgItem(parent,id));
    }
    [DllImport("user32.dll")] public static extern bool IsWindowEnabled(IntPtr h);
    [DllImport("user32.dll")] public static extern IntPtr GetMenu(IntPtr h);
    [DllImport("user32.dll")] public static extern int GetMenuItemCount(IntPtr h);
    public static int ListCount(IntPtr parent) {
        return (int)Msg(GetDlgItem(parent,106),0x1004,IntPtr.Zero,IntPtr.Zero);
    }
    public static void DoubleClickFirst(IntPtr parent) {
        IntPtr list = GetDlgItem(parent,106);
        // LVM_GETITEMPOSITION is a pointer-based message. Mouse hit-testing instead
        // uses the actual list header height in this process-independent smoke test.
        var header=Msg(list,0x101F,IntPtr.Zero,IntPtr.Zero);
        Rect rect;
        GetWindowRect(header,out rect);
        int y=rect.bottom-rect.top+6;
        var at=(IntPtr)((y<<16)|20);
        PostMessage(list,0x0201,(IntPtr)1,at);
        PostMessage(list,0x0202,IntPtr.Zero,at);
        PostMessage(list,0x0203,(IntPtr)1,at);
        PostMessage(list,0x0202,IntPtr.Zero,at);
    }
    [StructLayout(LayoutKind.Sequential)] struct Rect { public int left,top,right,bottom; }
    [DllImport("user32.dll")] static extern bool GetWindowRect(IntPtr window,out Rect rect);
    public static void Click(IntPtr parent, int id) {
        PostMessage(parent, 0x0111, (IntPtr)id, GetDlgItem(parent, id));
    }
}
'@
function Wait-Until([scriptblock]$Condition, [string]$Description, [int]$Seconds = 8) {
    $deadline = [DateTime]::UtcNow.AddSeconds($Seconds)
    do {
        if (& $Condition) { return }
        Start-Sleep -Milliseconds 60
    } until ([DateTime]::UtcNow -ge $deadline)
    throw "$Description; status=$([E1682Smoke]::Read($window, 112)); scan=$([E1682Smoke]::Read($window, 131))"
}
function Click([int]$Id) { [E1682Smoke]::Click($window, $Id) }
function Text([int]$Id) { [E1682Smoke]::Read($window, $Id) }
function Field([int]$Id, [string]$Value) { [E1682Smoke]::Write($window, $Id, $Value) }
