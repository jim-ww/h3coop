// Applies the game's runtime type registry (CoopCore's "types" command, run
// through runtime-types.sh) to the project:
// - enums with their item names
// - class properties as named fields of the class's structure, where the
//   compiled layouts left the bytes undefined
// - class constructors and input pin handlers as named functions; pin ids are
//   CRC32s of their names, looked up in the name lists given after the JSON
// - base classes and interfaces with their offsets in the structure's comment
import ghidra.app.cmd.function.CreateFunctionCmd;
import ghidra.app.script.GhidraScript;
import ghidra.app.util.NamespaceUtils;
import ghidra.program.model.address.Address;
import ghidra.program.model.data.*;
import ghidra.program.model.listing.CodeUnit;
import ghidra.program.model.listing.Function;
import ghidra.program.model.symbol.SourceType;

import com.google.gson.JsonArray;
import com.google.gson.JsonElement;
import com.google.gson.JsonObject;
import com.google.gson.JsonParser;

import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.HashMap;
import java.util.Map;
import java.util.zip.CRC32;

public class ImportRuntimeTypes extends GhidraScript {
    private static final CategoryPath CATEGORY = new CategoryPath("/h3coop");
    private static final int HAS_GETTER_SETTER = 16;

    private final Map<Long, String> names = new HashMap<>();
    private final Map<String, Integer> sizes = new HashMap<>();
    private DataTypeManager dtm;

    @Override
    protected void run() throws Exception {
        dtm = currentProgram.getDataTypeManager();
        String[] args = getScriptArgs();
        JsonArray types = JsonParser.parseString(Files.readString(Path.of(args[0]))).getAsJsonObject().getAsJsonArray("types");

        for (int i = 1; i < args.length; i++) {
            for (String name : Files.readAllLines(Path.of(args[i]))) {
                name = name.trim();
                if (!name.isEmpty()) {
                    CRC32 crc = new CRC32();
                    crc.update(name.getBytes(StandardCharsets.UTF_8));
                    names.putIfAbsent(crc.getValue(), name);
                }
            }
        }

        for (JsonElement element : types) {
            JsonObject type = element.getAsJsonObject();
            sizes.put(type.get("name").getAsString(), type.get("size").getAsInt());
        }

        int enums = 0, fields = 0, functions = 0;
        for (JsonElement element : types) {
            JsonObject type = element.getAsJsonObject();
            String name = type.get("name").getAsString();

            if (type.has("items")) {
                enums += importEnum(name, type) ? 1 : 0;
            }
            if (type.has("properties")) {
                fields += importClass(name, type);
                functions += nameFunctions(name, type);
            }
        }

        println("enums " + enums + ", property fields " + fields + ", functions named " + functions);
    }

    private static String typeName(String name) {
        return name.replace("::", "__").replace(" ", "");
    }

    private boolean importEnum(String name, JsonObject type) {
        int size = type.get("size").getAsInt();
        if (size != 1 && size != 2 && size != 4 && size != 8) {
            return false;
        }

        EnumDataType enumType = new EnumDataType(CATEGORY, typeName(name), size, dtm);
        for (JsonElement element : type.getAsJsonArray("items")) {
            JsonObject item = element.getAsJsonObject();
            try {
                enumType.add(item.get("name").getAsString(), item.get("value").getAsLong());
            }
            catch (IllegalArgumentException e) {
                // a duplicate name
            }
        }

        dtm.addDataType(enumType, DataTypeConflictHandler.REPLACE_HANDLER);
        return true;
    }

    private int importClass(String name, JsonObject type) {
        int size = type.get("size").getAsInt();
        if (size <= 0) {
            return 0;
        }

        DataType existing = dtm.getDataType(CATEGORY, typeName(name));
        Structure structure;
        if (existing instanceof Structure s) {
            structure = s;
        }
        else if (existing == null) {
            structure = (Structure) dtm.addDataType(new StructureDataType(CATEGORY, typeName(name), size, dtm),
                DataTypeConflictHandler.KEEP_HANDLER);
        }
        else {
            return 0;
        }

        StringBuilder layout = new StringBuilder("Runtime type " + name + ", " + size + " bytes.");
        for (String list : new String[] { "bases", "interfaces" }) {
            for (JsonElement element : type.getAsJsonArray(list)) {
                JsonObject part = element.getAsJsonObject();
                layout.append(list.equals("bases") ? " Base " : " Interface ")
                    .append(part.get("type").getAsString()).append(" at +0x")
                    .append(Long.toHexString(part.get("offset").getAsLong())).append('.');
            }
        }
        structure.setDescription(layout.toString());

        int placed = 0;
        for (JsonElement element : type.getAsJsonArray("properties")) {
            JsonObject property = element.getAsJsonObject();
            if ((property.get("flags").getAsInt() & HAS_GETTER_SETTER) != 0) {
                continue;
            }

            long offset = property.get("offset").getAsLong();
            String propertyType = property.get("type").getAsString();
            DataType fieldType = resolve(propertyType);
            int length = fieldType != null ? fieldType.getLength() : sizes.getOrDefault(propertyType, 0);

            if (length <= 0 || offset < 0 || offset + length > structure.getLength() || !undefined(structure, (int) offset, length)) {
                continue;
            }

            if (fieldType == null) {
                fieldType = new ArrayDataType(Undefined1DataType.dataType, length, 1, dtm);
            }

            try {
                structure.replaceAtOffset((int) offset, fieldType, length, property.get("name").getAsString(), propertyType);
                placed++;
            }
            catch (Exception e) {
                // overlaps something after all
            }
        }

        return placed;
    }

    private static boolean undefined(Structure structure, int offset, int length) {
        for (int at = offset; at < offset + length; at++) {
            DataTypeComponent component = structure.getComponentAt(at);
            if (component != null && !(component.getDataType() instanceof Undefined) && component.getDataType() != DataType.DEFAULT) {
                return false;
            }
        }
        return true;
    }

    private DataType resolve(String name) {
        DataType primitive = switch (name) {
            case "bool" -> BooleanDataType.dataType;
            case "int8" -> SignedByteDataType.dataType;
            case "uint8" -> ByteDataType.dataType;
            case "int16" -> ShortDataType.dataType;
            case "uint16" -> UnsignedShortDataType.dataType;
            case "int32" -> IntegerDataType.dataType;
            case "uint32" -> UnsignedIntegerDataType.dataType;
            case "int64" -> LongLongDataType.dataType;
            case "uint64" -> UnsignedLongLongDataType.dataType;
            case "float32" -> FloatDataType.dataType;
            case "float64" -> DoubleDataType.dataType;
            default -> null;
        };

        if (primitive != null) {
            return primitive;
        }

        DataType type = dtm.getDataType(CATEGORY, typeName(name));
        Integer size = sizes.get(name);
        // Only trust a compiled type whose size agrees with the runtime's.
        return type != null && (size == null || type.getLength() == size) ? type : null;
    }

    private int nameFunctions(String className, JsonObject type) throws Exception {
        int named = 0;
        String owner = className.replace(".", "_");

        for (JsonElement element : type.getAsJsonArray("constructors")) {
            named += name(element.getAsString(), owner, owner.substring(owner.lastIndexOf(':') + 1), null) ? 1 : 0;
        }

        for (JsonElement element : type.getAsJsonArray("pins")) {
            JsonObject pin = element.getAsJsonObject();
            long id = pin.get("id").getAsLong() & 0xffffffffL;
            String pinName = names.get(id);
            String label = "pin_" + (pinName != null ? pinName.replaceAll("\\W", "_") : String.format("%08x", id));
            named += name(pin.get("function").getAsString(), owner, label,
                "Input pin " + (pinName != null ? pinName : "") + " (id 0x" + Long.toHexString(id) + ")") ? 1 : 0;
        }

        return named;
    }

    private boolean name(String rva, String owner, String name, String comment) throws Exception {
        long offset = Long.decode(rva);
        if (offset <= 0 || offset > 0x10000000L) {
            return false; // outside the exe
        }

        Address address = currentProgram.getImageBase().add(offset);
        Function function = getFunctionAt(address);
        if (function == null) {
            new CreateFunctionCmd(address).applyTo(currentProgram, monitor);
            function = getFunctionAt(address);
        }

        if (function == null || function.getSymbol().getSource() == SourceType.USER_DEFINED) {
            return false;
        }

        if (function.getSymbol().getSource() == SourceType.DEFAULT || function.getSymbol().getSource() == SourceType.ANALYSIS) {
            function.setParentNamespace(NamespaceUtils.createNamespaceHierarchy(owner, null, currentProgram, SourceType.IMPORTED));
            function.setName(name, SourceType.IMPORTED);
        }

        if (comment != null) {
            currentProgram.getListing().setComment(address, CodeUnit.PLATE_COMMENT, comment);
        }

        return true;
    }
}
