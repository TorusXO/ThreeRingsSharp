import java.nio.file.*;
import java.util.*;
import java.util.stream.*;

/** Lists the imported clips that KnightAnimationExport can actually write. */
public final class AnimationCatalog {
    public static void main(String[] args) throws Exception {
        if (args.length != 1) throw new IllegalArgumentException("Usage: AnimationCatalog <rsrc directory>");
        Path root = Paths.get(args[0]).toAbsolutePath();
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
