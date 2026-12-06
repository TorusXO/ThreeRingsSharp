import java.lang.reflect.Array;
import java.nio.file.*;
import java.util.*;

/** Reads the legacy recipe implementations directly from the installed recipe.dat. */
public final class RecipeBinaryExport {
    static Object field(Object value, String name) throws Exception {
        return KnightAnimationExport.field(value, name);
    }
    static String ref(Object value) throws Exception {
        return value == null ? null : (String)field(value, "_name");
    }
    static Object value(Object value) throws Exception {
        if (value == null || value instanceof String || value instanceof Number || value instanceof Boolean) return value;
        if (value.getClass().getName().equals("com.threerings.config.ConfigReference")) return ref(value);
        if (value instanceof Enum) return ((Enum<?>)value).name();
        if (value instanceof Map) {
            Map<String,Object> result = new LinkedHashMap<>();
            for (Map.Entry<?,?> item : ((Map<?,?>)value).entrySet()) result.put(item.getKey().toString(), value(item.getValue()));
            return result;
        }
        if (value.getClass().isArray()) {
            List<Object> result = new ArrayList<>();
            for (int i=0; i<Array.getLength(value); i++) result.add(value(Array.get(value,i)));
            return result;
        }
        throw new IllegalArgumentException("Unsupported recipe value: " + value.getClass().getName());
    }
    static Map<String,Object> reference(Object object) throws Exception {
        if (object == null) return null;
        return KnightAnimationExport.map("name", ref(object), "arguments", value(field(object, "_arguments")));
    }
    static List<Object> ingredients(Object object) throws Exception {
        List<Object> result = new ArrayList<>();
        if (object == null) return result;
        for (Object item : (Object[])object) {
            String kind = item.getClass().getSimpleName();
            Map<String,Object> record = KnightAnimationExport.map("kind", kind, "count", field(item,"count"));
            if (kind.equals("Item") || kind.equals("LevelItem") || kind.equals("ChoiceLevelItem"))
                record.put("item", ref(field(item,"item")));
            if (kind.equals("LevelItem") || kind.equals("ChoiceLevelItem")) {
                record.put("minimum_level", field(item,"level"));
                record.put("upgrade", value(field(item,"upgrade")));
                record.put("keep_heat", field(item,"keepHeat"));
            }
            if (kind.equals("ChoiceLevelItem")) record.put("options", value(field(item,"options")));
            if (kind.equals("SpriteFoodMaterial")) record.put("rarity", field(item,"rarity"));
            if (!Set.of("Item","LevelItem","ChoiceLevelItem","SpriteFoodMaterial").contains(kind))
                throw new IllegalArgumentException("Unknown binary ingredient kind: "+kind);
            result.add(record);
        }
        return result;
    }
    static Map<String,Object> parameters(Object object) throws Exception {
        Map<String,Object> result = new LinkedHashMap<>();
        if (object == null) return result;
        for (Object parameter : (Object[])object) {
            String name = (String)field(parameter,"name");
            String[] paths = (String[])field(parameter,"paths");
            if (name == null || paths == null || paths.length == 0 || result.containsKey(name))
                throw new IllegalArgumentException("Unsupported recipe parameter: "+parameter);
            result.put(name,String.join(", ",paths));
        }
        return result;
    }
    public static void main(String[] args) throws Exception {
        if (args.length != 2) throw new IllegalArgumentException("Usage: RecipeBinaryExport <recipe.dat> <output.json>");
        Path source=Paths.get(args[0]).toAbsolutePath().normalize();
        Object[] entries=(Object[])KnightAnimationExport.read(source);
        List<Object> result=new ArrayList<>(entries.length);
        for (Object entry : entries) {
            Object impl=field(entry,"implementation");
            if (impl==null) throw new IllegalStateException("Missing implementation: "+field(entry,"_name"));
            String kind=impl.getClass().getSimpleName();
            Map<String,Object> record=KnightAnimationExport.map("name",field(entry,"_name"),"kind",kind,
                "parameters",parameters(field(entry,"parameters")));
            if (kind.equals("Original")) {
                Object raw=field(impl,"ingredients");
                if (raw==null) throw new IllegalStateException("Missing ingredients: "+record.get("name"));
                record.put("ingredients",ingredients(raw));
                record.put("output_item",ref(field(impl,"item")));
                record.put("output_count",field(impl,"count"));
                record.put("recipe_property",ref(field(impl,"recipeProp")));
                record.put("variant_table",ref(field(impl,"variantTable")));
                record.put("lock_item",field(impl,"lockItem"));
            } else if (kind.equals("Derived")) {
                record.put("recipe",reference(field(impl,"recipe")));
            } else throw new IllegalArgumentException("Unknown recipe implementation: "+kind);
            result.add(record);
        }
        Path output=Paths.get(args[1]).toAbsolutePath().normalize();
        Files.createDirectories(output.getParent());
        Files.writeString(output,KnightAnimationExport.json(result));
        System.out.println("Read "+result.size()+" complete recipes from "+source);
    }
}
