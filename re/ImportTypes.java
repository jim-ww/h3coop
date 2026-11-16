// Creates structures and enums in the HITMAN3.exe project from layouts.py's
// JSON (record layouts clang computed from the SDK headers and ZHMTools'
// generated types), under the category /h3coop. Then types the functions and
// globals of an optional sdk_symbols.py list with them. Run through
// import-types.sh.
import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.Address;
import ghidra.program.model.data.*;
import ghidra.program.model.listing.Function;
import ghidra.program.model.listing.ParameterImpl;
import ghidra.program.model.listing.ReturnParameterImpl;
import ghidra.program.model.listing.Variable;
import ghidra.program.model.symbol.SourceType;

import com.google.gson.JsonArray;
import com.google.gson.JsonElement;
import com.google.gson.JsonObject;
import com.google.gson.JsonParser;

import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

public class ImportTypes extends GhidraScript {
    private static final CategoryPath CATEGORY = new CategoryPath("/h3coop");
    private static final Pattern ARRAY = Pattern.compile("^(.*)\\[(\\d+)\\]$");

    private final Map<String, Composite> records = new HashMap<>();
    private final Map<String, DataType> enums = new HashMap<>();
    private DataTypeManager dtm;

    @Override
    protected void run() throws Exception {
        dtm = currentProgram.getDataTypeManager();
        JsonObject all = JsonParser.parseString(Files.readString(Path.of(getScriptArgs()[0]))).getAsJsonObject();
        JsonArray input = all.getAsJsonArray("records");

        for (JsonElement element : all.getAsJsonArray("enums")) {
            JsonObject definition = element.getAsJsonObject();
            String name = definition.get("name").getAsString();
            EnumDataType enumType = new EnumDataType(CATEGORY, name, definition.get("size").getAsInt(), dtm);

            for (Map.Entry<String, JsonElement> value : definition.getAsJsonObject("values").entrySet()) {
                try {
                    enumType.add(value.getKey(), value.getValue().getAsLong());
                }
                catch (IllegalArgumentException e) {
                    // a duplicate name or a value too large for the size
                }
            }

            enums.put(name, dtm.addDataType(enumType, DataTypeConflictHandler.REPLACE_HANDLER));
        }

        // First every record with its size, so members can refer to any of them.
        for (JsonElement element : input) {
            JsonObject record = element.getAsJsonObject();
            String name = typeName(record.get("name").getAsString());
            int size = record.get("size").getAsInt();
            Composite composite = record.get("union").getAsBoolean() ?
                new UnionDataType(CATEGORY, name, dtm) : new StructureDataType(CATEGORY, name, size, dtm);
            records.put(record.get("name").getAsString(),
                (Composite) dtm.addDataType(composite, DataTypeConflictHandler.REPLACE_HANDLER));
        }

        int placed = 0, skipped = 0;
        for (JsonElement element : input) {
            JsonObject record = element.getAsJsonObject();
            Composite composite = records.get(record.get("name").getAsString());
            int size = record.get("size").getAsInt();
            JsonArray members = record.getAsJsonArray("members");

            for (int i = 0; i < members.size(); i++) {
                JsonObject member = members.get(i).getAsJsonObject();
                int offset = member.get("offset").getAsInt();
                String kind = member.get("kind").getAsString();
                String name = member.get("name").getAsString();

                if (member.has("bits") && !member.get("bits").isJsonNull()) {
                    skipped++;
                    continue;
                }

                // Room up to the next member: a base's tail padding may hold the
                // derived class's first fields.
                int end = size;
                for (int j = i + 1; j < members.size(); j++) {
                    int next = members.get(j).getAsJsonObject().get("offset").getAsInt();
                    if (next > offset) {
                        end = next;
                        break;
                    }
                }

                DataType type = switch (kind) {
                    case "vfptr", "vbptr" -> new PointerDataType(VoidDataType.dataType, dtm);
                    default -> resolve(member.get("type").getAsString());
                };

                if (type == null || type.getLength() <= 0 || type.getLength() > end - offset) {
                    skipped++;
                    continue;
                }

                try {
                    if (composite instanceof Structure structure) {
                        structure.replaceAtOffset(offset, type, type.getLength(), name, member.get("type").getAsString());
                    }
                    else {
                        composite.add(type, type.getLength(), name, member.get("type").getAsString());
                    }
                    placed++;
                }
                catch (Exception e) {
                    skipped++;
                }
            }
        }

        println("records " + records.size() + ", enums " + enums.size() + ", members placed " + placed + ", left undefined " + skipped);

        if (getScriptArgs().length > 1) {
            applySymbols(Files.readAllLines(Path.of(getScriptArgs()[1])));
        }
    }

    // Lines of "address<TAB>kind<TAB>name<TAB>C type" from sdk_symbols.py.
    private void applySymbols(List<String> lines) throws Exception {
        int functions = 0, globals = 0, failed = 0;

        for (String line : lines) {
            String[] parts = line.split("\t", 4);
            Address address = toAddr(Long.decode(parts[0]));
            String ctype = parts[3];

            try {
                if (parts[1].equals("PATTERN_RELATIVE_GLOBAL")) {
                    // The SDK's global is a pointer to what lives at the address.
                    DataType pointer = resolve(ctype);
                    if (!(pointer instanceof Pointer p) || p.getDataType() == null || p.getDataType().getLength() <= 0) {
                        failed++;
                        continue;
                    }

                    DataType type = p.getDataType();
                    clearListing(address, address.add(type.getLength() - 1));
                    createData(address, type);
                    globals++;
                }
                else if (applySignature(getFunctionAt(address), ctype)) {
                    functions++;
                }
                else {
                    failed++;
                }
            }
            catch (Exception e) {
                failed++;
            }
        }

        println("typed functions " + functions + ", globals " + globals + ", failed " + failed);
    }

    // "ret(Type* th, Type& other, ...)": references become pointers, a first
    // parameter named th is the object.
    private boolean applySignature(Function function, String ctype) throws Exception {
        int open = ctype.indexOf('(');
        if (function == null || open < 0 || !ctype.endsWith(")")) {
            return false;
        }

        DataType returnType = ctype.substring(0, open).trim().equals("void") ? VoidDataType.dataType : resolve(ctype.substring(0, open));
        if (returnType == null) {
            returnType = Undefined8DataType.dataType;
        }

        List<Variable> parameters = new ArrayList<>();
        String list = ctype.substring(open + 1, ctype.length() - 1).trim();
        int index = 0;

        for (String parameter : splitTopLevel(list)) {
            parameter = parameter.trim();
            if (parameter.isEmpty() || parameter.equals("void")) {
                continue;
            }

            Matcher named = Pattern.compile("^(.*?[\\w>*&\\s])\\s*(\\w+)$").matcher(parameter);
            String typeText = parameter, name = "param_" + (index + 1);
            if (named.matches() && !named.group(1).trim().isEmpty() && resolve(parameter) == null) {
                typeText = named.group(1);
                name = named.group(2).equals("th") ? "this_" : named.group(2);
            }

            DataType type = resolve(typeText);
            if (type == null || type.getLength() > 8) {
                type = Undefined8DataType.dataType;
            }

            parameters.add(new ParameterImpl(name, type, currentProgram));
            index++;
        }

        function.updateFunction("__fastcall", new ReturnParameterImpl(returnType, currentProgram), parameters,
            Function.FunctionUpdateType.DYNAMIC_STORAGE_ALL_PARAMS, true, SourceType.IMPORTED);
        return true;
    }

    private static List<String> splitTopLevel(String text) {
        List<String> parts = new ArrayList<>();
        int depth = 0, start = 0;

        for (int i = 0; i < text.length(); i++) {
            char c = text.charAt(i);
            if (c == '<' || c == '(') depth++;
            else if (c == '>' || c == ')') depth--;
            else if (c == ',' && depth == 0) {
                parts.add(text.substring(start, i));
                start = i + 1;
            }
        }

        parts.add(text.substring(start));
        return parts;
    }

    private static String typeName(String name) {
        return name.replace("::", "__").replace(" ", "");
    }

    private DataType resolve(String text) {
        String type = text.replaceAll("\\b(const|volatile|class|struct|enum)\\b", "").replaceAll("\\s+>", ">").trim();

        Matcher array = ARRAY.matcher(type);
        if (array.matches()) {
            DataType element = resolve(array.group(1));
            int count = Integer.parseInt(array.group(2));
            return element == null || element.getLength() <= 0 || count == 0 ? null :
                new ArrayDataType(element, count, element.getLength(), dtm);
        }

        if (type.endsWith("*") || type.endsWith("&")) {
            DataType inner = resolve(type.substring(0, type.length() - 1));
            return new PointerDataType(inner == null ? VoidDataType.dataType : inner, dtm);
        }

        if (type.contains("(*)") || type.contains("(__cdecl *)")) {
            return new PointerDataType(VoidDataType.dataType, dtm);
        }

        DataType primitive = switch (type) {
            case "bool" -> BooleanDataType.dataType;
            case "char", "signed char", "int8_t", "int8", "CHAR", "INT8" -> SignedByteDataType.dataType;
            case "unsigned char", "uint8_t", "uint8", "BYTE", "UCHAR", "UINT8", "BOOLEAN" -> ByteDataType.dataType;
            case "short", "int16_t", "int16", "SHORT", "INT16" -> ShortDataType.dataType;
            case "unsigned short", "uint16_t", "uint16", "wchar_t", "WORD", "WCHAR", "USHORT", "UINT16" -> UnsignedShortDataType.dataType;
            case "int", "long", "int32_t", "int32", "LONG", "INT", "INT32", "BOOL", "HRESULT" -> IntegerDataType.dataType;
            case "unsigned int", "unsigned long", "uint32_t", "uint32", "DWORD", "UINT", "ULONG", "UINT32" -> UnsignedIntegerDataType.dataType;
            case "long long", "int64_t", "int64", "intptr_t", "ptrdiff_t", "LONGLONG", "INT64" -> LongLongDataType.dataType;
            case "unsigned long long", "uint64_t", "uint64", "size_t", "uintptr_t", "QWORD", "DWORD64", "ULONGLONG", "UINT64", "ULONG_PTR", "SIZE_T" -> UnsignedLongLongDataType.dataType;
            case "HANDLE", "HWND", "HMODULE", "LPVOID", "PVOID" -> new PointerDataType(VoidDataType.dataType, dtm);
            case "float", "float32" -> FloatDataType.dataType;
            case "double", "float64" -> DoubleDataType.dataType;
            default -> null;
        };

        if (primitive != null) {
            return primitive;
        }

        DataType record = records.get(type);
        return record != null ? record : enums.get(type);
    }
}
