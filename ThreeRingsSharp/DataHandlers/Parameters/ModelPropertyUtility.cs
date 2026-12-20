using com.threerings.config;
using com.threerings.opengl.material.config;
using com.threerings.opengl.model.config;
using com.threerings.opengl.renderer.config;
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text.RegularExpressions;
using ThreeRingsSharp.Utility;
using ThreeRingsSharp.XansData.Extensions;
using ThreeRingsSharp.XansData.XML.ConfigReferences;
using static com.threerings.opengl.model.config.ModelConfig;
using static com.threerings.opengl.model.config.ModelConfig.Imported;

namespace ThreeRingsSharp.DataHandlers.Parameters {

	/// <summary>
	/// Specialized methods to pull specific data out of models via their directs.
	/// </summary>
	public class ModelPropertyUtility {
		private static readonly Regex TexturePath = new Regex(
			@"^implementation\.material_mappings\[(\d+)\]\.material\[""Texture""\]\[""File""\]$");
		private static readonly Regex AttachmentPath = new Regex(@"^implementation\.attachments\[(\d+)\]\.model$");

		internal static void ApplySurfaceArguments(ModelConfig model, Dictionary<string, dynamic> arguments) {
			foreach (Parameter parameter in model.parameters) {
				if (parameter is Parameter.Direct direct && arguments.TryGetValue(direct.name, out object value)) {
					ApplySurfaceDirect(model, direct, value);
				} else if (parameter is Parameter.Choice choice) {
					string selected = arguments.TryGetValue(choice.name, out object optionName)
						? optionName as string : choice.choice;
					var option = choice.options.FirstOrDefault(candidate => candidate.name == selected);
					if (option == null) continue;
					foreach (var entry in choice.directs) {
						if (option.arguments.containsKey(entry.name))
							ApplySurfaceDirect(model, entry, option.arguments.get(entry.name));
					}
				}
			}
		}

		private static void ApplySurfaceDirect(ModelConfig model, Parameter.Direct direct, object value) {
			foreach (string path in direct.paths) {
				Match texture = TexturePath.Match(path);
				if (texture.Success && (value == null || value is string) &&
					model.implementation is Imported imported &&
					int.TryParse(texture.Groups[1].Value, out int materialIndex) && materialIndex < imported.materialMappings.Length) {
					var mapping = imported.materialMappings[materialIndex];
					var material = mapping.material;
					if (material == null) continue;
					var textureRef = material.getArguments().get("Texture") as ConfigReference;
					if (textureRef == null) continue;
					textureRef = textureRef.SetArgumentOnClone("File", value);
					mapping.material = material.SetArgumentOnClone("Texture", textureRef);
					continue;
				}
				Match attachment = AttachmentPath.Match(path);
				if (attachment.Success && (value == null || value is ConfigReference) &&
					model.implementation is ArticulatedConfig articulated &&
					int.TryParse(attachment.Groups[1].Value, out int index) && index < articulated.attachments.Length) {
					articulated.attachments[index].model = (ConfigReference)value;
				}
			}
		}

		/// <summary>
		/// Assuming this is a <see cref="ModelConfig"/> storing textures, this will try to find the textures from its parameters. Additionally, it will find the default texture of the model, and return the <see cref="XChoice"/> that uses this default if applicable.
		/// </summary>
		/// <param name="cfg"></param>
		/// <param name="defaultTextureFromVisibleMesh"></param>
		/// <returns></returns>
		public static (List<string>, string, XChoice) FindTexturesAndActiveFromDirects(ModelConfig cfg, string defaultTextureFromVisibleMesh) {
			SKAnimatorToolsProxy.SetProgressState(ProgressBarState.ExtraWork);

			XChoice defaultChoice = null;

			List<string> retn = new List<string>();
			if (cfg.implementation is Imported imported) {
				(string[], string) info = GetDefaultTexturesAndActive(imported, defaultTextureFromVisibleMesh);
				retn.AddRange(info.Item1);
				defaultTextureFromVisibleMesh = info.Item2;
			}
			if (ConfigReferenceBootstrapper.InstalledReferences != null) {
				// The headless worker has already applied the active surface arguments to the model instance.
				SKAnimatorToolsProxy.SetProgressState(ProgressBarState.OK);
				return (retn, defaultTextureFromVisibleMesh, null);
			}
			

			SKAnimatorToolsProxy.IncrementEnd(cfg.parameters.Length);
			foreach (Parameter param in cfg.parameters) {
				if (param is Parameter.Choice choice) {
					XChoice cho = new XChoice(cfg, choice);

					// Find a direct that looks like it's got textures.
					foreach (XDirect direct in cho.Directs.Values) {
						XDirect.DirectPointer ptr = direct.ValuePointer;
						if (ptr.DereferencedPath.Contains("material_mappings") && ptr.DereferencedPath.EndsWith("file")) {
							// bingo!
							foreach (KeyValuePair<string, XChoice.XOption> data in cho.Options) {
								XChoice.XOption option = data.Value;
								object value = option.Original.arguments.getOrDefault(direct.Name, null);
								if (value is string str) {
									retn.Add(str);
									if (defaultChoice == null) {
										defaultChoice = cho;
									}
								}
							}
						}
					}
					
				}

				SKAnimatorToolsProxy.IncrementProgress();
			}

			SKAnimatorToolsProxy.SetProgressState(ProgressBarState.OK);
			return (retn, defaultTextureFromVisibleMesh, defaultChoice);
		}

		/// <summary>
		/// Returns the currently active textures for each of the <see cref="MaterialMapping"/>s within this <see cref="ModelConfig"/>.<para/>
		/// This will only pull the textures actively in use by the model. Any other variants will not be acquired.
		/// </summary>
		/// <param name="model"></param>
		/// <returns></returns>
		public static string[] GetDefaultTextures(Imported model) {

			string[] textures = new string[model.materialMappings.Length];
			SKAnimatorToolsProxy.IncrementEnd(textures.Length);

			for (int index = 0; index < model.materialMappings.Length; index++) {
				MaterialMapping mapping = model.materialMappings[index];
				ConfigReference texRef = mapping.material?.getArguments().getOrDefault("Texture", null) as ConfigReference;
				if (texRef != null) {
					string file = (string)texRef.getArguments().getOrDefault("File", null);
					if (file != null) {
						textures[index] = file;
					}
				}
				SKAnimatorToolsProxy.IncrementProgress();
			}
			return textures;
		}

		public static (string[], string) GetDefaultTexturesAndActive(Imported model, string defFromVisibleMesh) {

			string[] textures = new string[model.materialMappings.Length];
			SKAnimatorToolsProxy.IncrementEnd(textures.Length);

			for (int index = 0; index < model.materialMappings.Length; index++) {
				MaterialMapping mapping = model.materialMappings[index];
				ConfigReference texRef = mapping.material?.getArguments().getOrDefault("Texture", null) as ConfigReference;
				if (texRef != null) {
					string file = (string)texRef.getArguments().getOrDefault("File", null);
					if (file != null) {
						textures[index] = file;
						if (mapping.texture == defFromVisibleMesh) {
							defFromVisibleMesh = file;
						}
					}
				}
				SKAnimatorToolsProxy.IncrementProgress();
			}

			return (textures, defFromVisibleMesh);
		}
	}
}
