// Answers questions about the analysed HITMAN3.exe; run through query.sh.
//
//   decompile <addr>...    C of the functions containing each address
//   xrefs <addr>           references to an address, with their functions
//   symbols <regex>        symbols (functions, vtables, RTTI) matching a name
//   field <offset>... [in <start> <end>]
//                          instructions using [reg+offset], marked when writing
//
// Addresses are virtual addresses (0x140...) or exe+RVA (exe+0x2ed580).
import ghidra.app.decompiler.DecompInterface;
import ghidra.app.decompiler.DecompileResults;
import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.Address;
import ghidra.program.model.lang.OperandType;
import ghidra.program.model.listing.Function;
import ghidra.program.model.listing.Instruction;
import ghidra.program.model.listing.InstructionIterator;
import ghidra.program.model.scalar.Scalar;
import ghidra.program.model.symbol.Reference;
import ghidra.program.model.symbol.Symbol;
import ghidra.program.model.symbol.SymbolIterator;

import java.io.PrintWriter;
import java.util.Arrays;
import java.util.regex.Pattern;

public class Query extends GhidraScript {
    private PrintWriter out;

    @Override
    protected void run() throws Exception {
        // The first argument is the file the answer goes to.
        String[] all = getScriptArgs();
        String[] args = Arrays.copyOfRange(all, 1, all.length);

        try (PrintWriter writer = new PrintWriter(all[0])) {
            out = writer;
            answer(args);
        }
    }

    private void answer(String[] args) throws Exception {
        if (args.length < 1) {
            out.println("usage: decompile|containing|xrefs|symbols|functions|disasm|field ...");
            return;
        }

        switch (args[0]) {
            case "decompile" -> {
                DecompInterface decompiler = new DecompInterface();
                decompiler.openProgram(currentProgram);

                for (int i = 1; i < args.length; i++) {
                    Function function = getFunctionContaining(address(args[i]));

                    if (function == null) {
                        out.println("// no function at " + args[i]);
                        continue;
                    }

                    DecompileResults results = decompiler.decompileFunction(function, 120, monitor);
                    out.println("// " + function.getName() + " @ " + function.getEntryPoint());
                    out.println(results.decompileCompleted() ? results.getDecompiledFunction().getC() : "// " + results.getErrorMessage());
                }
            }
            case "callswith" -> {
                // Calls to args[1] whose second argument (EDX) is set to the
                // constant args[2] within the eight instructions before.
                long wanted = Long.decode(args[2]);
                for (Reference reference : getReferencesTo(address(args[1]))) {
                    if (!reference.getReferenceType().isCall()) {
                        continue;
                    }
                    Instruction instruction = getInstructionAt(reference.getFromAddress());
                    for (int i = 0; i < 8 && instruction != null; i++) {
                        instruction = instruction.getPrevious();
                        if (instruction == null) {
                            break;
                        }
                        String text = instruction.toString();
                        if (text.startsWith("MOV EDX,") || text.startsWith("MOV RDX,")) {
                            try {
                                if (Long.decode(text.substring(text.indexOf(',') + 1)) == wanted) {
                                    Function function = getFunctionContaining(reference.getFromAddress());
                                    out.println(reference.getFromAddress() + " in " + (function == null ? "?" : function.getName(true)));
                                }
                            }
                            catch (NumberFormatException e) {
                            }
                            break;
                        }
                    }
                }
            }
            case "containing" -> {
                for (int i = 1; i < args.length; i++) {
                    Function function = getFunctionContaining(address(args[i]));
                    out.println(args[i] + " " + (function == null ? "?" : function.getName(true) + " @ " + function.getEntryPoint()));
                }
            }
            case "xrefs" -> {
                for (int i = 1; i < args.length; i++) {
                    if (args.length > 2) {
                        out.println("== " + args[i]);
                    }
                    for (Reference reference : getReferencesTo(address(args[i]))) {
                        Address from = reference.getFromAddress();
                        Function function = getFunctionContaining(from);
                        out.println(from + " " + reference.getReferenceType() + " in " +
                            (function == null ? "?" : function.getName(true) + " @ " + function.getEntryPoint()));
                    }
                }
            }
            case "symbols" -> {
                Pattern pattern = Pattern.compile(args[1]);
                SymbolIterator symbols = currentProgram.getSymbolTable().getAllSymbols(false);
                int count = 0;

                while (symbols.hasNext() && count < 500) {
                    Symbol symbol = symbols.next();
                    String name = symbol.getName(true);

                    if (pattern.matcher(name).find()) {
                        out.println(symbol.getAddress() + " " + name);
                        count++;
                    }
                }
            }
            case "disasm" -> {
                Address at = address(args[1]);
                int count = args.length > 2 ? Integer.decode(args[2]) : 40;
                for (int i = 0; i < count; i++) {
                    Instruction instruction = getInstructionAt(at);
                    if (instruction == null) {
                        disassemble(at);
                        instruction = getInstructionAt(at);
                    }
                    if (instruction == null) {
                        out.println(at + " ?");
                        break;
                    }
                    out.println(at + " " + instruction);
                    at = instruction.getMaxAddress().add(1);
                }
            }
            case "functions" -> {
                Address start = address(args[1]);
                Address end = address(args[2]);
                for (Function function : currentProgram.getFunctionManager().getFunctions(start, true)) {
                    if (function.getEntryPoint().compareTo(end) >= 0) {
                        break;
                    }
                    out.println(function.getEntryPoint() + " " + function.getName(true) + " " + function.getBody().getNumAddresses());
                }
            }
            case "field" -> {
                // field <offset>... [in <start> <end>]
                java.util.Set<Long> offsets = new java.util.HashSet<>();
                Address start = null, end = null;
                for (int i = 1; i < args.length; i++) {
                    if (args[i].equals("in") && i + 2 < args.length) {
                        start = address(args[i + 1]);
                        end = address(args[i + 2]);
                        break;
                    }
                    offsets.add(Long.decode(args[i]));
                }
                InstructionIterator instructions = start == null
                    ? currentProgram.getListing().getInstructions(true)
                    : currentProgram.getListing().getInstructions(start, true);
                int count = 0;

                while (instructions.hasNext() && count < 2000) {
                    monitor.checkCancelled();
                    Instruction instruction = instructions.next();
                    if (end != null && instruction.getAddress().compareTo(end) >= 0) {
                        break;
                    }

                    for (int op = 0; op < instruction.getNumOperands(); op++) {
                        if ((instruction.getOperandType(op) & OperandType.DYNAMIC) == 0) {
                            continue;
                        }

                        boolean found = false;
                        for (Object part : instruction.getOpObjects(op)) {
                            if (part instanceof Scalar scalar && offsets.contains(scalar.getSignedValue())) {
                                found = true;
                            }
                        }

                        if (!found) {
                            continue;
                        }

                        Function function = getFunctionContaining(instruction.getAddress());
                        out.println(instruction.getAddress() + (op == 0 ? " write " : " read  ") + instruction + "    in " +
                            (function == null ? "?" : function.getName(true) + " @ " + function.getEntryPoint()));
                        count++;
                    }
                }
            }
            default -> out.println("unknown query " + args[0]);
        }
    }

    private Address address(String text) {
        if (text.startsWith("exe+")) {
            return currentProgram.getImageBase().add(Long.decode(text.substring(4)));
        }

        return toAddr(Long.decode(text));
    }
}
