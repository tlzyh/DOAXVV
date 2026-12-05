// Print what each address is: containing function, symbol, data, and for a
// vtable-like address the RTTI class name from the complete object locator.
//
// analyzeHeadless ... -postScript WhatIs.java <out_file> <hex addr>...
//@category DOAXVV

import java.io.*;

import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.Address;
import ghidra.program.model.listing.*;
import ghidra.program.model.mem.Memory;
import ghidra.program.model.symbol.*;

public class WhatIs extends GhidraScript {
    @Override
    public void run() throws Exception {
        String[] args = getScriptArgs();
        PrintWriter out = new PrintWriter(new FileWriter(args[0]));
        Memory mem = currentProgram.getMemory();
        long base = currentProgram.getImageBase().getOffset();
        for (int i = 1; i < args.length; i++) {
            Address a = toAddr(Long.parseUnsignedLong(args[i], 16));
            StringBuilder sb = new StringBuilder(args[i]);
            Function f = getFunctionContaining(a);
            if (f != null)
                sb.append(" in ").append(f.getName(true)).append(" @ ").append(f.getEntryPoint())
                    .append(" +").append(Long.toHexString(a.subtract(f.getEntryPoint())));
            Symbol s = getSymbolAt(a);
            if (s != null)
                sb.append(" sym ").append(s.getName(true));
            Data d = getDataContaining(a);
            if (d != null)
                sb.append(" data ").append(d.getDataType().getName()).append(" @ ").append(d.getAddress());
            try {
                // MSVC x64: vtable[-1] -> COL; COL+0xc = RVA of type descriptor; TD+0x10 = name
                long col = mem.getLong(a.subtract(8));
                Address colA = toAddr(col);
                if (mem.contains(colA) && mem.getInt(colA) == 1) {
                    int td = mem.getInt(colA.add(0xc));
                    Address name = toAddr(base + td + 0x10);
                    StringBuilder n = new StringBuilder();
                    for (int k = 0; k < 200; k++) {
                        byte c = mem.getByte(name.add(k));
                        if (c == 0)
                            break;
                        n.append((char) c);
                    }
                    sb.append(" rtti ").append(n);
                }
            } catch (Exception e) {
                // not a vtable
            }
            out.println(sb);
        }
        out.close();
    }
}
