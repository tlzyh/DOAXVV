// Decompile the functions that reference a set of seeds, plus their callees,
// into one text file per seed.
//
// analyzeHeadless <proj> doaxvv -process DOAX_VV.exe -noanalysis -readOnly
//     -scriptPath tools\ghidra -postScript DumpRefs.java <out_dir> <depth> <seed>...
//
// seed forms:
//   str:ACSCLS          every occurrence of the bytes (with a NUL) in memory
//   rtti:HairEquipmentObject   vtable(s) of the class; dumps every slot
//   fn:140123456        a function entry point
//   addr:140123456      functions referencing this address
//   range:140100000-140110000   every function starting in the range
//@category DOAXVV

import java.io.*;
import java.util.*;

import ghidra.app.decompiler.*;
import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.*;
import ghidra.program.model.listing.*;
import ghidra.program.model.mem.*;
import ghidra.program.model.symbol.*;

public class DumpRefs extends GhidraScript {
    DecompInterface dec;
    PrintWriter out;
    Set<Address> done = new HashSet<>();

    @Override
    public void run() throws Exception {
        String[] args = getScriptArgs();
        File dir = new File(args[0]);
        dir.mkdirs();
        int depth = Integer.parseInt(args[1]);
        dec = new DecompInterface();
        dec.openProgram(currentProgram);
        for (int i = 2; i < args.length; i++) {
            String seed = args[i];
            String file = seed.replaceAll("[^A-Za-z0-9_]", "_") + ".c";
            out = new PrintWriter(new FileWriter(new File(dir, file)));
            done.clear();
            List<Function> roots = resolve(seed);
            out.println("// seed " + seed + " roots " + roots.size());
            Deque<Function> level = new ArrayDeque<>(roots);
            for (int d = 0; d <= depth && !level.isEmpty(); d++) {
                Deque<Function> next = new ArrayDeque<>();
                for (Function f : level) {
                    if (!done.add(f.getEntryPoint()))
                        continue;
                    emit(f, d);
                    for (Function c : f.getCalledFunctions(monitor))
                        if (!c.isThunk() && !c.isExternal() && c.getBody().getNumAddresses() < 20000)
                            next.add(c);
                }
                level = next;
            }
            out.close();
            println("wrote " + file + " functions " + done.size());
        }
    }

    void emit(Function f, int d) {
        out.println("\n// ==== depth " + d + " " + f.getName() + " @ " + f.getEntryPoint()
            + " size " + f.getBody().getNumAddresses());
        StringBuilder callers = new StringBuilder();
        for (Function c : f.getCallingFunctions(monitor))
            callers.append(" ").append(c.getEntryPoint());
        out.println("// callers" + callers);
        DecompileResults r = dec.decompileFunction(f, 120, monitor);
        if (r.decompileCompleted())
            out.println(r.getDecompiledFunction().getC());
        else
            out.println("// decompile failed: " + r.getErrorMessage());
    }

    List<Function> resolve(String seed) throws Exception {
        String kind = seed.substring(0, seed.indexOf(':'));
        String val = seed.substring(seed.indexOf(':') + 1);
        List<Function> fs = new ArrayList<>();
        Listing listing = currentProgram.getListing();
        if (kind.equals("fn")) {
            Function f = getFunctionAt(toAddr(Long.parseUnsignedLong(val, 16)));
            if (f != null)
                fs.add(f);
        } else if (kind.equals("range")) {
            String[] ab = val.split("-");
            Address lo = toAddr(Long.parseUnsignedLong(ab[0], 16));
            Address hi = toAddr(Long.parseUnsignedLong(ab[1], 16));
            for (Function f : currentProgram.getFunctionManager().getFunctions(lo, true)) {
                if (f.getEntryPoint().compareTo(hi) >= 0)
                    break;
                fs.add(f);
            }
        } else if (kind.equals("addr")) {
            refsTo(toAddr(Long.parseUnsignedLong(val, 16)), fs, 0);
        } else if (kind.equals("str")) {
            byte[] pat = (val + "\0").getBytes("ISO-8859-1");
            Memory mem = currentProgram.getMemory();
            Address a = mem.getMinAddress();
            while (true) {
                a = mem.findBytes(a, pat, null, true, monitor);
                if (a == null)
                    break;
                out.println("// string at " + a);
                for (int back = 0; back <= 0x40; back += 8)
                    refsTo(a.subtract(back), fs, back);
                a = a.add(1);
            }
        } else if (kind.equals("rtti")) {
            SymbolTable st = currentProgram.getSymbolTable();
            for (Symbol s : st.getAllSymbols(true)) {
                String n = s.getName(true);
                if (!s.getName().equals("vftable") || !n.contains(val + "::"))
                    continue;
                if (!n.startsWith(val + "::") && !n.contains("::" + val + "::"))
                    continue;
                out.println("// vftable " + n + " at " + s.getAddress());
                Address v = s.getAddress();
                for (int k = 0; k < 64; k++) {
                    Address slot = v.add(8L * k);
                    if (k > 0 && st.getPrimarySymbol(slot) != null
                        && st.getPrimarySymbol(slot).getSource() != SourceType.DEFAULT)
                        break;
                    long p = currentProgram.getMemory().getLong(slot);
                    Function f = getFunctionAt(toAddr(p));
                    if (f == null)
                        break;
                    out.println("//   slot " + k + " -> " + f.getName() + " @ " + f.getEntryPoint());
                    fs.add(f);
                }
            }
        }
        return fs;
    }

    void refsTo(Address a, List<Function> fs, int back) {
        for (Reference r : getReferencesTo(a)) {
            Function f = getFunctionContaining(r.getFromAddress());
            out.println("//   ref to " + a + (back > 0 ? " (string-" + back + ")" : "") + " from "
                + r.getFromAddress() + " in " + (f == null ? "?" : f.getName()));
            if (f != null && !fs.contains(f))
                fs.add(f);
            else if (f == null) {
                // a data pointer: follow one level (tables of descriptors)
                for (Reference r2 : getReferencesTo(r.getFromAddress())) {
                    Function g = getFunctionContaining(r2.getFromAddress());
                    out.println("//     ref to table " + r.getFromAddress() + " from " + r2.getFromAddress()
                        + " in " + (g == null ? "?" : g.getName()));
                    if (g != null && !fs.contains(g))
                        fs.add(g);
                }
            }
        }
    }
}
