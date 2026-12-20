import java.nio.file.*;
import java.util.*;
import java.util.stream.*;

/** Distinguish the player export catalog from the selected model's named live animations. */
public final class AnimationCatalog {
    // The game exporter uses the player bind pose. Shared bone names alone
    // are insufficient: other rigs can use the same names under different parents.
    private static void collectParents(Object node, String parent, Map<String,String> parents) {
        String name = ModelInspect.label(ModelInspect.opt(node, "name"));
        parents.put(name, parent);
        for (Object child : ModelInspect.children(ModelInspect.opt(node, "children")))
            collectParents(child, name, parents);
    }

    private static Object implementation(Path model) throws Exception {
        Object config = KnightAnimationExport.read(model);
        if (!config.getClass().getName().equals("com.threerings.opengl.model.config.ModelConfig"))
            throw new IllegalArgumentException("Select a model configuration.");
        return ModelInspect.opt(config, "implementation");
    }

    private static Object inheritedImplementation(Path root, Path model) throws Exception {
        Set<Path> seen = new HashSet<>();
        while (seen.add(model)) {
            Object impl = implementation(model);
            if (impl == null || !impl.getClass().getName().equals("com.threerings.opengl.model.config.ModelConfig$Derived"))
                return impl;
            Object reference = ModelInspect.opt(impl, "model");
            if (reference == null) return impl;
            String name = (String)reference.getClass().getMethod("getName").invoke(reference);
            if (name == null || name.isBlank()) return impl;
            Path base = root.resolve(name.replace('\\', '/').replaceFirst("^/+", "")).normalize();
            if (!base.startsWith(root) || !Files.isRegularFile(base)) return impl;
            model = base;
        }
        throw new IllegalArgumentException("Circular reference in the model inheritance chain.");
    }

    private static Map<String,String> rig(Object impl) {
        Map<String,String> parents = new HashMap<>();
        Object root = ModelInspect.opt(impl, "root");
        if (root != null) collectParents(root, null, parents);
        return parents;
    }

    private static boolean supportsPlayerClips(Path root, Object impl) throws Exception {
        Map<String,String> selected = rig(impl);
        Path playerPath = root.resolve("character/pc/model.dat");
        if (selected.isEmpty() || !Files.isRegularFile(playerPath)) return false;
        Map<String,String> player = rig(implementation(playerPath));
        return !player.isEmpty() && selected.entrySet().containsAll(player.entrySet());
    }

    private static void listMappings(Path root, Object impl) {
        Set<String> names = new LinkedHashSet<>();
        Set<String> fileClips = new LinkedHashSet<>();
        for (Object mapping : ModelInspect.children(ModelInspect.opt(impl, "animationMappings"))) {
            String name = ModelInspect.label(ModelInspect.opt(mapping, "name"));
            Object animation = ModelInspect.opt(mapping, "animation");
            if (animation == null || name.isBlank() || name.contains("\n") || name.contains("\r")) continue;
            names.add(name);
            try {
                Path reference = root.resolve(String.valueOf(animation.getClass().getMethod("getName").invoke(animation))).normalize();
                if (reference.startsWith(root) && Files.isRegularFile(reference)) fileClips.add(name);
            } catch (ReflectiveOperationException | InvalidPathException ignored) {
                // Runtime mappings can still be previewed.
            }
        }
        System.out.println("TRS_ANIMATION_CATALOG:" + KnightAnimationExport.json(
            ModelInspect.map("mapped", true, "clips", new ArrayList<>(names), "fileClips", new ArrayList<>(fileClips))));
    }

    public static void main(String[] args) throws Exception {
        if (args.length < 1 || args.length > 2) throw new IllegalArgumentException("Usage: AnimationCatalog <rsrc directory> [model.dat]");
        Path root = Paths.get(args[0]).toAbsolutePath().normalize();
        if (args.length == 2) {
            Path model = Paths.get(args[1]).toAbsolutePath().normalize();
            if (!model.startsWith(root)) throw new IllegalArgumentException("Model outside resource directory");
            Object impl = inheritedImplementation(root, model);
            if (!supportsPlayerClips(root, impl)) {
                listMappings(root, impl);
                return;
            }
        }
        Path pc = root.resolve("character/pc");
        List<String> clips = new ArrayList<>();
        try (Stream<Path> files = Files.walk(pc)) {
            for (Path path : files.filter(p -> p.toString().endsWith(".dat") && Files.isRegularFile(p)).sorted().collect(Collectors.toList())) {
                try {
                    Object config = KnightAnimationExport.read(path);
                    if (!config.getClass().getName().equals("com.threerings.opengl.model.config.AnimationConfig")) continue;
                    Object impl = KnightAnimationExport.field(config, "implementation");
                    if (impl.getClass().getName().endsWith("AnimationConfig$Imported"))
                        clips.add(pc.relativize(path).toString().replace('\\', '/').replaceFirst("\\.dat$", ""));
                } catch (Exception ignored) {
                    // The game directory also has unrelated and removed configs.
                }
            }
        }
        System.out.println("TRS_ANIMATION_CATALOG:" + KnightAnimationExport.json(clips));
    }
}
