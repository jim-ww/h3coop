// Names addresses in the analysed HITMAN3.exe and saves them in the project;
// run through annotate.sh. Each line of the input file is
// "address<TAB>kind<TAB>name<TAB>comment": kind "function" makes sure a
// function starts there and names it, "data" names the address only. Names
// may use "::" for namespaces (classes), e.g. ZHitman5::GetFlagEntity.
import ghidra.app.cmd.function.CreateFunctionCmd;
import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.Address;
import ghidra.program.model.listing.CodeUnit;
import ghidra.program.model.listing.Function;
import ghidra.program.model.symbol.Namespace;
import ghidra.program.model.symbol.SourceType;
import ghidra.program.model.symbol.Symbol;
import ghidra.app.util.NamespaceUtils;

import java.nio.file.Files;
import java.nio.file.Path;
import java.util.List;

public class Annotate extends GhidraScript {
    @Override
    protected void run() throws Exception {
        List<String> lines = Files.readAllLines(Path.of(getScriptArgs()[0]));
        int named = 0, failed = 0;

        for (String line : lines) {
            if (line.isBlank() || line.startsWith("#")) {
                continue;
            }

            String[] parts = line.split("\t", 4);
            try {
                annotate(toAddr(Long.decode(parts[0])), parts[1], parts[2], parts.length > 3 ? parts[3] : "");
                named++;
            }
            catch (Exception e) {
                println("failed: " + line + ": " + e.getMessage());
                failed++;
            }
        }

        println("named " + named + ", failed " + failed);
    }

    private void annotate(Address address, String kind, String fullName, String comment) throws Exception {
        int split = fullName.lastIndexOf("::");
        String name = split < 0 ? fullName : fullName.substring(split + 2);
        Namespace namespace = split < 0 ? currentProgram.getGlobalNamespace() :
            NamespaceUtils.createNamespaceHierarchy(fullName.substring(0, split), null, currentProgram, SourceType.IMPORTED);

        if (kind.equals("function")) {
            Function function = getFunctionAt(address);

            if (function == null) {
                new CreateFunctionCmd(address).applyTo(currentProgram, monitor);
                function = getFunctionAt(address);
            }

            if (function == null) {
                throw new Exception("no function can start here");
            }

            function.setParentNamespace(namespace);
            function.setName(name, SourceType.IMPORTED);
        }
        else {
            Symbol symbol = getSymbolAt(address);

            if (symbol != null && symbol.getSource() == SourceType.DEFAULT) {
                symbol.setNameAndNamespace(name, namespace, SourceType.IMPORTED);
            }
            else {
                currentProgram.getSymbolTable().createLabel(address, name, namespace, SourceType.IMPORTED);
            }
        }

        if (!comment.isEmpty()) {
            currentProgram.getListing().setComment(address, CodeUnit.PLATE_COMMENT, comment);
        }
    }
}
