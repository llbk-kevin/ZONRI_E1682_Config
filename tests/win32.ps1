function Resolve-E1682Executable([string]$Exe) {
    if ($Exe) { return (Resolve-Path -LiteralPath $Exe -ErrorAction Stop).Path }
    $files = @(Get-ChildItem -LiteralPath (Join-Path $PSScriptRoot '..\dist') -File -Filter 'E1682Config-v*.exe' -ErrorAction Stop |
        Where-Object { $_.Name -match '^E1682Config-v[0-9]+\.[0-9]+\.[0-9]+\.exe$' })
    if ($files.Count -ne 1) {
        throw "Expected one versioned EXE in dist. Run cmake --build build --target portable, or supply -Exe."
    }
    return $files[0].FullName
}

Add-Type -ReferencedAssemblies System.Drawing -TypeDefinition @'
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
    [DllImport("kernel32.dll", SetLastError=true)] static extern IntPtr OpenProcess(uint access, bool inherit, uint pid);
    [DllImport("kernel32.dll", SetLastError=true)] static extern IntPtr VirtualAllocEx(IntPtr process, IntPtr address, UIntPtr size, uint allocation, uint protection);
    [DllImport("kernel32.dll")] static extern bool VirtualFreeEx(IntPtr process, IntPtr address, UIntPtr size, uint freeType);
    [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr handle);
    [DllImport("kernel32.dll", SetLastError=true)] static extern bool ReadProcessMemory(IntPtr process, IntPtr address, byte[] output, UIntPtr size, out UIntPtr read);
    [DllImport("kernel32.dll")] static extern bool WriteProcessMemory(IntPtr process, IntPtr address, byte[] data, UIntPtr size, out UIntPtr written);
    public static string StatusPart(IntPtr parent, int pane) {
        IntPtr status = GetDlgItem(parent, 112);
        if (status == IntPtr.Zero) return "";
        uint id;
        GetWindowThreadProcessId(status, out id);
        IntPtr process = OpenProcess(0x18, false, id);
        if (process == IntPtr.Zero) throw new System.ComponentModel.Win32Exception();
        IntPtr buffer = IntPtr.Zero;
        var bytes = new byte[2048];
        var size = (UIntPtr)bytes.Length;
        try {
            buffer = VirtualAllocEx(process, IntPtr.Zero, size, 0x3000, 4);
            if (buffer == IntPtr.Zero) throw new System.ComponentModel.Win32Exception();
            // SB_GETTEXTW uses an address in the target process.
            int chars = Msg(status, 0x40D, (IntPtr)(pane + 1), buffer).ToInt32() & 0xffff;
            if (chars >= bytes.Length / 2) throw new InvalidOperationException("Status pane exceeds test buffer");
            UIntPtr read;
            if (!ReadProcessMemory(process, buffer, bytes, size, out read))
                throw new System.ComponentModel.Win32Exception();
            return Encoding.Unicode.GetString(bytes, 0, chars * 2);
        } finally {
            if (buffer != IntPtr.Zero) VirtualFreeEx(process, buffer, UIntPtr.Zero, 0x8000);
            CloseHandle(process);
        }
    }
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
    [StructLayout(LayoutKind.Sequential)] struct ListItem {
        public uint mask;
        public int item, subItem;
        public uint state, stateMask;
        public IntPtr text;
        public int capacity, image;
        public IntPtr param;
        public int indent, groupId;
        public uint columnCount;
        public IntPtr columns, formats;
        public int group;
    }
    public static string ResultText(IntPtr parent, int row, int column) {
        IntPtr list = GetDlgItem(parent,106);
        uint id;
        GetWindowThreadProcessId(list, out id);
        IntPtr process = OpenProcess(0x38, false, id);
        if (process == IntPtr.Zero) throw new System.ComponentModel.Win32Exception();
        IntPtr buffer = IntPtr.Zero, itemStorage = IntPtr.Zero;
        int itemBytes = Marshal.SizeOf(typeof(ListItem));
        try {
            buffer = VirtualAllocEx(process, IntPtr.Zero, (UIntPtr)512, 0x3000, 4);
            if (buffer == IntPtr.Zero) throw new System.ComponentModel.Win32Exception();
            const int offset = 128;
            var item = new ListItem { item = row, subItem = column, text = buffer + offset, capacity = (512 - offset) / 2 };
            itemStorage = Marshal.AllocHGlobal(itemBytes);
            Marshal.StructureToPtr(item, itemStorage, false);
            var wire = new byte[itemBytes];
            Marshal.Copy(itemStorage, wire, 0, itemBytes);
            UIntPtr transferred;
            if (!WriteProcessMemory(process, buffer, wire, (UIntPtr)itemBytes, out transferred))
                throw new System.ComponentModel.Win32Exception();
            int chars = (int)Msg(list, 0x1073, (IntPtr)row, buffer); // LVM_GETITEMTEXTW
            if (chars == 0) return "";
            var text = new byte[chars * 2];
            if (!ReadProcessMemory(process, buffer + offset, text, (UIntPtr)text.Length, out transferred))
                throw new System.ComponentModel.Win32Exception();
            return Encoding.Unicode.GetString(text);
        } finally {
            if (itemStorage != IntPtr.Zero) Marshal.FreeHGlobal(itemStorage);
            if (buffer != IntPtr.Zero) VirtualFreeEx(process, buffer, UIntPtr.Zero, 0x8000);
            CloseHandle(process);
        }
    }
    public static int SelectedResult(IntPtr parent) {
        return (int)Msg(GetDlgItem(parent,106),0x100C,(IntPtr)(-1),(IntPtr)2); // LVM_GETNEXTITEM / LVNI_SELECTED
    }
    public static void ClickResult(IntPtr parent, int row, bool activate) {
        if (row < 0 || row >= ListCount(parent)) throw new ArgumentOutOfRangeException("row");
        IntPtr list = GetDlgItem(parent,106);
        var header = Msg(list,0x101F,IntPtr.Zero,IntPtr.Zero);
        Rect rect;
        GetWindowRect(header,out rect);
        int top = rect.bottom - rect.top;
        // LVM_APPROXIMATEVIEWRECT yields the report's current, DPI-aware row pitch.
        int four = Msg(list,0x1040,(IntPtr)4,(IntPtr)(-1)).ToInt32() >> 16;
        int five = Msg(list,0x1040,(IntPtr)5,(IntPtr)(-1)).ToInt32() >> 16;
        int pitch = five - four;
        if (pitch < 6 && row > 0) throw new InvalidOperationException("Unable to measure list rows");
        var at = (IntPtr)(((top + row * pitch + 6) << 16) | 20);
        // Queue both ends of each click before the native control starts its drag detection.
        PostMessage(list,0x0201,(IntPtr)1,at);
        PostMessage(list,0x0202,IntPtr.Zero,at);
        if (activate) {
            PostMessage(list,0x0203,(IntPtr)1,at);
            PostMessage(list,0x0202,IntPtr.Zero,at);
        }
    }
    [StructLayout(LayoutKind.Sequential)] struct Rect { public int left,top,right,bottom; }
    [DllImport("user32.dll")] static extern bool GetWindowRect(IntPtr window,out Rect rect);
    [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr window,int cmd);
    [DllImport("user32.dll")] static extern bool RedrawWindow(IntPtr window,IntPtr rect,IntPtr region,uint flags);
    [DllImport("user32.dll")] static extern bool PrintWindow(IntPtr window,IntPtr dc,uint flags);
    [DllImport("user32.dll")] static extern IntPtr SetThreadDpiAwarenessContext(IntPtr value);
    [DllImport("user32.dll",EntryPoint="SystemParametersInfoW")] static extern bool ReadSetting(uint action,uint size,out int value,uint flags);
    [StructLayout(LayoutKind.Sequential)] struct Contrast { public uint size, flags; public IntPtr scheme; }
    [DllImport("user32.dll",EntryPoint="SystemParametersInfoW")] static extern bool ReadContrast(uint action,uint size,ref Contrast value,uint flags);
    public static bool AnimatedCue() {
        int animated;
        var hc=new Contrast(); hc.size=(uint)Marshal.SizeOf(typeof(Contrast));
        return ReadSetting(0x1042,0,out animated,0) && animated!=0 &&
               ReadContrast(0x42,hc.size,ref hc,0) && (hc.flags&1)==0;
    }
    public static int ButtonEdge(IntPtr window) {
        var old=SetThreadDpiAwarenessContext(new IntPtr(-4));
        try {
            Rect w,b;
            GetWindowRect(window,out w);
            GetWindowRect(GetDlgItem(window,122),out b);
            using(var bitmap=new System.Drawing.Bitmap(w.right-w.left,w.bottom-w.top)) {
                using(var g=System.Drawing.Graphics.FromImage(bitmap)) {
                    var dc=g.GetHdc();
                    RedrawWindow(window,IntPtr.Zero,IntPtr.Zero,0x585);
                    try {if(!PrintWindow(window,dc,2)) return -1;} finally {g.ReleaseHdc(dc);}
                }
                return bitmap.GetPixel(b.left-w.left+1,(b.top+b.bottom)/2-w.top).ToArgb() & 0xffffff;
            }
        } finally {SetThreadDpiAwarenessContext(old);}
    }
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
    throw "$Description; status=$(Status-Part 0); scan=$(Text 131); details=$(Status-Part 2)"
}
function Click([int]$Id) { [E1682Smoke]::Click($window, $Id) }
function Status-Part([int]$Pane) { [E1682Smoke]::StatusPart($window, $Pane) }
function Text([int]$Id) { [E1682Smoke]::Read($window, $Id) }
function Field([int]$Id, [string]$Value) { [E1682Smoke]::Write($window, $Id, $Value) }

# Select by the actual source address. Do not persist the test adapter in the user's preferences.
function Set-TestAdapter([string]$Source) {
    if (!$Source) { return }
    $combo = [E1682Smoke]::GetDlgItem($window,100)
    $count = [E1682Smoke]::Send($window,100,0x146,0,0)
    for ($i=0; $i -lt $count; ++$i) {
        $length = [E1682Smoke]::Send($window,100,0x149,$i,0)
        if ($length -lt 1) { continue }
        $label = [Text.StringBuilder]::new($length + 1)
        [void][E1682Smoke]::SendMessage($combo,0x148,[IntPtr]$i,$label)
        if ($label.ToString().EndsWith(" $Source")) {
            if ([E1682Smoke]::Send($window,100,0x14e,$i,0) -eq $i) { return }
        }
    }
    throw "No active adapter with IPv4 address $Source"
}
function Find-TestEndpoint([string]$Address, [int]$Port, [string]$Mac = '') {
    for ($i=0; $i -lt [E1682Smoke]::ListCount($window); ++$i) {
        if ([E1682Smoke]::ResultText($window,$i,0) -eq "${Address}:$Port" -and
            (!$Mac -or [E1682Smoke]::ResultText($window,$i,1) -eq $Mac)) {return $i}
    }
    return -1
}
