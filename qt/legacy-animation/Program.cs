using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text;
using com.threerings.config;
using Newtonsoft.Json;
using ThreeRingsSharp;
using ThreeRingsSharp.DataHandlers;
using ThreeRingsSharp.DataHandlers.AnimationHandlers;
using ThreeRingsSharp.Utility;
using ThreeRingsSharp.XansData;
using ThreeRingsSharp.XansData.IO.GLTF;
using ThreeRingsSharp.XansData.XML.ConfigReferences;

internal static class Program
{
    private static int Main(string[] args)
    {
        Console.OutputEncoding = new UTF8Encoding(false);
        try
        {
            if (args.Length != 3 && args.Length != 4)
                throw new ArgumentException("Usage: LegacyAnimation <rsrc> <model.dat> <output.glb> [clip]");

            var resources = new DirectoryInfo(args[0]);
            var source = new FileInfo(args[1]);
            var output = new FileInfo(args[2]);
            if (!resources.Exists || !source.Exists ||
                !source.FullName.StartsWith(resources.FullName.TrimEnd('\\', '/') + Path.DirectorySeparatorChar,
                    StringComparison.OrdinalIgnoreCase))
                throw new ArgumentException("Choose a Clyde model inside the configured resource folder.");
            if (!string.Equals(output.Extension, ".glb", StringComparison.OrdinalIgnoreCase) || output.Exists)
                throw new ArgumentException("Use a new .glb output file.");
            output.Directory.Create();
            // The original logger writes a fixed filename. Keep it in this export's temporary directory.
            Environment.CurrentDirectory = output.DirectoryName;
            SKAnimatorToolsProxy.PreferSpeedOverFeedback = true;
            ResourceDirectoryGrabber.ResourceDirectory = resources;
            ConfigReferenceBootstrapper.InstalledReferences = LoadConfigReferences(resources);
            GLTFExporter.EmbedTextures = true;
            Model3D.MultiplyScaleByHundred = false;
            Model3D.ProtectAgainstZeroScale = false;

            string selected = args.Length == 4 ? args[3] : null;
            var failures = new Dictionary<string, string>();
            AnimationConfigHandler.ExportClip = selected;
            AnimationConfigHandler.ReportExportFailure = (name, reason) =>
            {
                failures[name] = reason;
                Console.Error.WriteLine("Skipped " + name + ": " + reason);
            };
            var models = new List<Model3D>();
            ClydeFileHandler.HandleClydeFile(source, models, isBaseFile: true);
            foreach (var model in models)
                model.Animations.RemoveAll(animation => animation.Keyframes.Count == 0 ||
                    (selected != null && animation.Name != selected));
            var names = models.SelectMany(m => m.Animations).Select(a => a.Name).Distinct().ToArray();
            if (names.Length == 0)
                throw new InvalidOperationException(selected == null ? "The legacy exporter found no supported clips." :
                    "The legacy exporter could not convert the selected clip: " + selected);

            Model3D.ExportIntoOne(output, ModelFormat.GLTF, models.ToArray());
            File.WriteAllText(Path.ChangeExtension(output.FullName, ".warnings.json"),
                JsonConvert.SerializeObject(failures), new UTF8Encoding(false));
            Console.WriteLine("TRS_LEGACY_EXPORTED:" + JsonConvert.SerializeObject(names));
            return 0;
        }
        catch (Exception error)
        {
            Console.Error.WriteLine(error);
            return 1;
        }
    }

    private static ConfigReferenceContainer LoadConfigReferences(DirectoryInfo resources)
    {
        var container = new ConfigReferenceContainer();
        foreach (string name in new[] { "material", "texture" })
        {
            var file = new FileInfo(Path.Combine(resources.FullName, "config", name + ".dat"));
            if (!file.Exists)
                continue;
            var importer = ClydeFileHandler.GetAppropriateImporter(file);
            if (importer == null)
                throw new InvalidDataException("Cannot open the installed " + name + " config table.");
            try
            {
                if (!(importer.readObject() is ManagedConfig[] configs))
                    throw new InvalidDataException("Invalid installed " + name + " config table.");
                foreach (ManagedConfig config in configs)
                {
                    string entry = config?.getName();
                    if (!string.IsNullOrEmpty(entry))
                        container.ReferencesByEntryName[entry] = config;
                }
                Console.WriteLine("Loaded " + configs.Length + " entries from " + name + ".dat.");
            }
            finally
            {
                importer.close();
            }
        }
        return container;
    }
}
