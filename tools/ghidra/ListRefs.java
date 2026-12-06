// Print functions that reference an address, without decompiling.
// analyzeHeadless ... -postScript ListRefs.java <hex addr>
//@category DOAXVV

import java.util.*;

import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.Address;
import ghidra.program.model.listing.Function;
import ghidra.program.model.symbol.Reference;

public class ListRefs extends GhidraScript {
    @Override
    public void run() throws Exception {
        for (String arg : getScriptArgs()) {
            Address a = toAddr(Long.parseUnsignedLong(arg, 16));
            Set<String> seen = new TreeSet<>();
            for (Reference r : getReferencesTo(a)) {
                Function f = getFunctionContaining(r.getFromAddress());
                if (f != null)
                    seen.add(f.getEntryPoint() + " " + f.getBody().getNumAddresses());
            }
            println("== " + arg + " functions " + seen.size());
            for (String s : seen)
                println(s);
        }
    }
}
