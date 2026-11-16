// Names virtual functions after the classes whose vtables (found by Ghidra's
// RTTI analyzer) hold them: Class::vf<slot>. A function shared by several
// vtables is named after the first class (by address) that lists it, with the
// others in a comment. Only functions Ghidra named itself are renamed.
import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.Address;
import ghidra.program.model.listing.CodeUnit;
import ghidra.program.model.listing.Function;
import ghidra.program.model.mem.Memory;
import ghidra.program.model.symbol.Namespace;
import ghidra.program.model.symbol.SourceType;
import ghidra.program.model.symbol.Symbol;
import ghidra.program.model.symbol.SymbolIterator;
import ghidra.app.util.NamespaceUtils;

import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;

public class NameVtables extends GhidraScript {
    private record Slot(String owner, int index) {}

    @Override
    protected void run() throws Exception {
        Memory memory = currentProgram.getMemory();
        Map<Address, List<Slot>> slots = new LinkedHashMap<>();
        SymbolIterator symbols = currentProgram.getSymbolTable().getSymbols("vftable");

        List<Symbol> vtables = new ArrayList<>();
        symbols.forEach(vtables::add);
        vtables.sort((a, b) -> a.getAddress().compareTo(b.getAddress()));

        for (Symbol vtable : vtables) {
            String owner = vtable.getParentNamespace().getName(true);

            for (int index = 0; index < 1024; index++) {
                Address entry = vtable.getAddress().add(index * 8L);
                if (index > 0 && currentProgram.getSymbolTable().getPrimarySymbol(entry) != null) {
                    break; // the next vtable or other labelled data
                }

                Function function;
                try {
                    function = getFunctionAt(toAddr(memory.getLong(entry)));
                }
                catch (Exception e) {
                    break;
                }

                if (function == null) {
                    break;
                }

                slots.computeIfAbsent(function.getEntryPoint(), k -> new ArrayList<>()).add(new Slot(owner, index));
            }
        }

        int named = 0;
        for (Map.Entry<Address, List<Slot>> entry : slots.entrySet()) {
            monitor.checkCancelled();
            Function function = getFunctionAt(entry.getKey());
            List<Slot> owners = entry.getValue();
            Slot first = owners.get(0);

            if (function.getSymbol().getSource() == SourceType.DEFAULT) {
                Namespace namespace = NamespaceUtils.createNamespaceHierarchy(first.owner(), null, currentProgram, SourceType.ANALYSIS);
                function.setParentNamespace(namespace);
                function.setName("vf" + first.index(), SourceType.ANALYSIS);
                named++;

                if (owners.size() > 1) {
                    StringBuilder others = new StringBuilder("Also in vtables of:");
                    for (int i = 1; i < owners.size() && i < 20; i++) {
                        others.append(' ').append(owners.get(i).owner()).append(" (slot ").append(owners.get(i).index()).append(')');
                    }
                    if (owners.size() > 20) {
                        others.append(" and ").append(owners.size() - 20).append(" more");
                    }
                    currentProgram.getListing().setComment(entry.getKey(), CodeUnit.PLATE_COMMENT, others.toString());
                }
            }
        }

        println("virtual functions " + slots.size() + ", named " + named);
    }
}
