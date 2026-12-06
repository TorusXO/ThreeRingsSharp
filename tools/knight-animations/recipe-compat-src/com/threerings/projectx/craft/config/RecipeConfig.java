package com.threerings.projectx.craft.config;
import com.threerings.config.ConfigReference;
import com.threerings.config.ParameterizedConfig;
/** Legacy field layout retained by installed recipe.dat but absent from current game jars.
 * Compile-only stubs supply the Java 25 game type names to the Java 21 compiler;
 * at runtime the actual game classes supply those types. */
public class RecipeConfig extends ParameterizedConfig {
  public Implementation implementation;
  public static abstract class Implementation extends com.threerings.util.i implements com.threerings.export.d {
    public IngredientConfig[] ingredients;
    public ConfigReference<?> recipeProp;
    public boolean lockItem;
    public ConfigReference<?> item;
    public ConfigReference<?> variantTable;
    public int count = 1;
  }
  public static class Original extends Implementation { }
  public static class Derived extends Implementation {
    public ConfigReference<?> recipe;
  }
}
