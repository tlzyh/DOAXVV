// Pre-script for the 65 MB DOAX_VV.exe: the address-table analyzer runs out of
// memory on it, and the rest of the defaults are enough for reading code.
//@category DOAXVV

import ghidra.app.script.GhidraScript;

public class PreAnalysis extends GhidraScript {
    @Override
    public void run() throws Exception {
        setAnalysisOption(currentProgram, "Create Address Tables", "false");
        setAnalysisOption(currentProgram, "Condense Filler Bytes", "false");
        println("analysis options set");
    }
}
