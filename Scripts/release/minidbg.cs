// MiniDbg - tiny Windows debugger + dbghelp symbolizer used to find CrashDuringStaticInit (exit code 777006).
// Usage: minidbg.exe <exePath> [args...]
// Prints first-chance exceptions (code, address, RIP/RSP, symbol) and scans the stack for return addresses.
using System;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;

class MiniDbg
{
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    struct STARTUPINFO
    {
        public int cb; public IntPtr lpReserved; public IntPtr lpDesktop; public IntPtr lpTitle;
        public int dwX, dwY, dwXSize, dwYSize, dwXCountChars, dwYCountChars, dwFillAttribute, dwFlags;
        public short wShowWindow, cbReserved2; public IntPtr lpReserved2, hStdInput, hStdOutput, hStdError;
    }
    [StructLayout(LayoutKind.Sequential)]
    struct PROCESS_INFORMATION { public IntPtr hProcess, hThread; public int dwProcessId, dwThreadId; }

    [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    static extern bool CreateProcess(string app, StringBuilder cmd, IntPtr pa, IntPtr ta, bool inherit, uint flags, IntPtr env, string cwd, ref STARTUPINFO si, out PROCESS_INFORMATION pi);
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool WaitForDebugEvent(IntPtr ev, uint ms);
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool ContinueDebugEvent(uint pid, uint tid, uint status);
    [DllImport("kernel32.dll", SetLastError = true)] static extern IntPtr OpenThread(uint access, bool inherit, uint tid);
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool GetThreadContext(IntPtr hThread, IntPtr ctx);
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool ReadProcessMemory(IntPtr hProc, IntPtr addr, byte[] buf, int size, out IntPtr read);
    [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr h);
    [DllImport("kernel32.dll")] static extern bool TerminateProcess(IntPtr h, uint code);

    [DllImport("dbghelp.dll", SetLastError = true, CharSet = CharSet.Ansi)]
    static extern bool SymInitialize(IntPtr hProc, string search, bool invade);
    [DllImport("dbghelp.dll", SetLastError = true)] static extern uint SymSetOptions(uint opts);
    [DllImport("dbghelp.dll", SetLastError = true, CharSet = CharSet.Ansi)]
    static extern ulong SymLoadModuleEx(IntPtr hProc, IntPtr hFile, string image, string module, ulong baseAddr, uint size, IntPtr data, uint flags);
    [DllImport("dbghelp.dll", SetLastError = true, CharSet = CharSet.Ansi)]
    static extern bool SymFromAddr(IntPtr hProc, ulong addr, out ulong disp, IntPtr symInfo);

    static IntPtr hProc;
    static string Sym(ulong addr)
    {
        IntPtr buf = Marshal.AllocHGlobal(2048);
        try
        {
            for (int i = 0; i < 2048; i++) Marshal.WriteByte(buf, i, 0);
            Marshal.WriteInt32(buf, 0, 88);        // SizeOfStruct
            Marshal.WriteInt32(buf, 80, 500);      // MaxNameLen
            ulong disp;
            if (SymFromAddr(hProc, addr, out disp, buf))
            {
                string name = Marshal.PtrToStringAnsi(new IntPtr(buf.ToInt64() + 84));
                return name + "+0x" + disp.ToString("x");
            }
            return null;
        }
        finally { Marshal.FreeHGlobal(buf); }
    }

    static string Reg(ulong v) { return "0x" + v.ToString("x"); }

    static int Main(string[] args)
    {
        if (args.Length < 1) { Console.WriteLine("usage: minidbg <exe> [args]"); return 1; }
        string exe = Path.GetFullPath(args[0]);
        StringBuilder cmd = new StringBuilder("\"" + exe + "\"");
        for (int i = 1; i < args.Length; i++) cmd.Append(" " + args[i]);
        STARTUPINFO si = new STARTUPINFO(); si.cb = Marshal.SizeOf(typeof(STARTUPINFO));
        PROCESS_INFORMATION pi;
        uint flags = 0x00000002; // DEBUG_ONLY_THIS_PROCESS
        if (!CreateProcess(exe, cmd, IntPtr.Zero, IntPtr.Zero, false, flags, IntPtr.Zero, Path.GetDirectoryName(exe), ref si, out pi))
        {
            Console.WriteLine("CreateProcess failed: " + Marshal.GetLastWin32Error());
            return 2;
        }
        hProc = pi.hProcess;
        Console.WriteLine("debuggee pid=" + pi.dwProcessId + " exe=" + exe);
        SymSetOptions(0x00000002 | 0x00000004 | 0x00000010); // UNDNAME | DEFERRED_LOADS | LOAD_LINES
        bool symOk = SymInitialize(hProc, null, false);
        // image size from the PE header (SizeOfImage = optional header + 56 for PE32+)
        uint imgSize = 0; ulong realBase = 0;
        try
        {
            using (FileStream fs = File.OpenRead(exe))
            using (BinaryReader br = new BinaryReader(fs))
            {
                fs.Seek(0x3C, SeekOrigin.Begin); int peOff = br.ReadInt32();
                fs.Seek(peOff + 24 + 56, SeekOrigin.Begin); imgSize = br.ReadUInt32();
            }
        }
        catch { imgSize = 0; }
        ulong modBase = 0;
        Console.WriteLine("SymInitialize=" + symOk + " imgSize=" + Reg(imgSize));

        IntPtr ev = Marshal.AllocHGlobal(256);
        IntPtr ctx = Marshal.AllocHGlobal(0x600);
        uint dbgPid = (uint)pi.dwProcessId;
        DateTime t0 = DateTime.UtcNow;
        int exceptions = 0;
        while ((DateTime.UtcNow - t0).TotalSeconds < 40)
        {
            for (int i = 0; i < 256; i++) Marshal.WriteByte(ev, i, 0);
            if (!WaitForDebugEvent(ev, 500)) continue;
            uint code = (uint)Marshal.ReadInt32(ev, 0);
            uint pid = (uint)Marshal.ReadInt32(ev, 4);
            uint tid = (uint)Marshal.ReadInt32(ev, 8);
            dbgPid = pid;
            uint cont = 0x00010002; // DBG_CONTINUE
            if (code == 1) // EXCEPTION_EVENT
            {
                uint exCode = (uint)Marshal.ReadInt32(ev, 16);
                ulong exAddr = (ulong)Marshal.ReadInt64(ev, 16 + 16);
                uint nParams = (uint)Marshal.ReadInt32(ev, 16 + 24);
                uint firstChance = (uint)Marshal.ReadInt32(ev, 16 + 152);
                bool isBreak = (exCode == 0x80000003 || exCode == 0x4000001F);
                if (isBreak)
                {
                    cont = 0x00010002;
                }
                else
                {
                    exceptions++;
                    Console.WriteLine("EXCEPTION #" + exceptions + " firstChance=" + firstChance + " code=0x" + exCode.ToString("x8") + " addr=" + Reg(exAddr) + " nParams=" + nParams);
                    string sym = Sym(exAddr);
                    Console.WriteLine("  fault symbol: " + (sym ?? "<unresolved>"));
                    ulong rsp = 0, rip = 0;
                    IntPtr hThread = OpenThread(0x0008 | 0x0040 | 0x0002, false, tid); // GET_CONTEXT | QUERY_INFORMATION | SET_INFORMATION?
                    if (hThread != IntPtr.Zero)
                    {
                        for (int i = 0; i < 0x600; i++) Marshal.WriteByte(ctx, i, 0);
                        Marshal.WriteInt32(ctx, 0x30, 0x0010000B); // CONTEXT_FULL | CONTEXT_AMD64
                        if (GetThreadContext(hThread, ctx))
                        {
                            rsp = (ulong)Marshal.ReadInt64(ctx, 0x98);
                            rip = (ulong)Marshal.ReadInt64(ctx, 0xF8);
                            Console.WriteLine("  rip=" + Reg(rip) + " (" + (Sym(rip) ?? "?") + ") rsp=" + Reg(rsp));
                            // stack scan
                            byte[] stack = new byte[0x400];
                            IntPtr got;
                            if (ReadProcessMemory(hProc, new IntPtr((long)rsp), stack, stack.Length, out got))
                            {
                                int shown = 0;
                                for (int o = 0; o + 8 <= stack.Length && shown < 14; o += 8)
                                {
                                    ulong v = BitConverter.ToUInt64(stack, o);
                                    if (v < 0x1000) continue;
                                    string s = Sym(v);
                                    if (s != null)
                                    {
                                        Console.WriteLine("  stack[+" + o.ToString("x3") + "] " + Reg(v) + "  " + s);
                                        shown++;
                                    }
                                }
                            }
                        }
                        CloseHandle(hThread);
                    }
                    Console.Out.Flush();
                    cont = 0x80010001; // DBG_EXCEPTION_NOT_HANDLED -> let the app's own crash handler see it
                }
            }
            else if (code == 5) // EXIT_PROCESS
            {
                uint exitCode = (uint)Marshal.ReadInt32(ev, 16);
                Console.WriteLine("EXIT_PROCESS code=" + exitCode + " (0x" + exitCode.ToString("x") + ")");
                ContinueDebugEvent(pid, tid, 0x00010002);
                break;
            }
            else if (code == 3) // CREATE_PROCESS
            {
                realBase = (ulong)Marshal.ReadInt64(ev, 16 + 24);
                modBase = SymLoadModuleEx(hProc, IntPtr.Zero, exe, null, realBase, imgSize, IntPtr.Zero, 0);
                Console.WriteLine("CREATE_PROCESS base=" + Reg(realBase) + " -> SymLoadModuleEx=" + Reg(modBase) + " err=" + Marshal.GetLastWin32Error());
            }
            else if (code == 6) // LOAD_DLL
            {
                // keep silent
            }
            ContinueDebugEvent(pid, tid, cont);
        }
        try { TerminateProcess(hProc, 0); } catch { }
        Marshal.FreeHGlobal(ev); Marshal.FreeHGlobal(ctx);
        return 0;
    }
}

