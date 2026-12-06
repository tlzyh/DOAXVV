// List the instructions that use one of the given scalar operands (hex), with their functions.
//
// analyzeHeadless <proj> doaxvv -process DOAX_VV.exe -noanalysis -readOnly
//     -scriptPath tools\ghidra -postScript FindScalar.java <out_file> <hex>...
//@category DOAXVV

import java.io.*;
import java.util.*;

import ghidra.app.script.GhidraScript;
import ghidra.program.model.listing.*;
import ghidra.program.model.scalar.Scalar;

public class FindScalar extends GhidraScript {
    @Override
    public void run() throws Exception {
        String[] args = getScriptArgs();
        Set<Long> want = new HashSet<>();
        for (int i = 1; i < args.length; i++)
            want.add(Long.parseUnsignedLong(args[i], 16));
        PrintWriter out = new PrintWriter(new FileWriter(args[0]));
        int hits = 0;
        for (Instruction ins : currentProgram.getListing().getInstructions(true)) {
            for (int k = 0; k < ins.getNumOperands(); k++) {
                for (Object o : ins.getOpObjects(k)) {
                    if (!(o instanceof Scalar))
                        continue;
                    long v = ((Scalar) o).getUnsignedValue();
                    if (!want.contains(v))
                        continue;
                    Function f = getFunctionContaining(ins.getAddress());
                    out.println(String.format("%x %s  %s", v, ins.getAddress(), ins)
                        + "  in " + (f == null ? "?" : f.getName() + " @ " + f.getEntryPoint()));
                    hits++;
                }
            }
        }
        out.close();
        println("hits " + hits);
    }
}
