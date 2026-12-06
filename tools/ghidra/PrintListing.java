// Print the listing of one function.
// analyzeHeadless ... -postScript PrintListing.java <out_file> <hex entry>
//@category DOAXVV

import java.io.*;
import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.Address;
import ghidra.program.model.listing.*;

public class PrintListing extends GhidraScript {
    @Override
    public void run() throws Exception {
        String[] args = getScriptArgs();
        PrintWriter out = new PrintWriter(new FileWriter(args[0]));
        Address a = toAddr(Long.parseUnsignedLong(args[1], 16));
        Function f = getFunctionAt(a);
        if (f == null)
            f = getFunctionContaining(a);
        out.println(f.getName() + " @ " + f.getEntryPoint() + " size " + f.getBody().getNumAddresses());
        InstructionIterator it = currentProgram.getListing().getInstructions(f.getBody(), true);
        while (it.hasNext()) {
            Instruction ins = it.next();
            out.println(ins.getAddress() + "  " + ins);
        }
        out.close();
        println("wrote " + f.getName());
    }
}
