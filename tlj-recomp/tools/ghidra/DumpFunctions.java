// Every function Ghidra found, one per line, tab separated: entry, the ranges of
// its body (start-end, end exclusive), and what refers to the entry (type@from).
// tools/score_ghidra.py compares it with our catalog.
//   analyzeHeadless <proj> <name> -import <work/rebased/module> \
//     -scriptPath tools/ghidra -postScript DumpFunctions.java <out.tsv>
// @category Analysis

import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.*;
import ghidra.program.model.listing.*;
import ghidra.program.model.symbol.*;
import java.io.PrintWriter;

public class DumpFunctions extends GhidraScript {
    @Override
    public void run() throws Exception {
        try (PrintWriter out = new PrintWriter(getScriptArgs()[0], "UTF-8")) {
            for (Function f : currentProgram.getFunctionManager().getFunctions(true)) {
                StringBuilder ranges = new StringBuilder(), refs = new StringBuilder();
                for (AddressRange r : f.getBody())
                    ranges.append(ranges.length() > 0 ? "," : "").append(String.format("%x-%x",
                        r.getMinAddress().getOffset(), r.getMaxAddress().getOffset() + 1));
                int n = 0;
                for (Reference r : getReferencesTo(f.getEntryPoint())) {
                    if (n++ == 6) break;
                    refs.append(refs.length() > 0 ? "," : "")
                        .append(r.getReferenceType()).append("@").append(r.getFromAddress());
                }
                out.printf("%x\t%s\t%s%n", f.getEntryPoint().getOffset(), ranges, refs);
            }
        }
    }
}
