using com.threerings.config;
using com.threerings.expr;
using com.threerings.expr.util;
using com.threerings.math;
using com.threerings.opengl.model.config;
using System;
using System.Collections.Generic;
using System.Data;
using System.Drawing;
using System.IO;
using System.Linq;
using ThreeRingsSharp.DataHandlers.Expressions;
using ThreeRingsSharp.Utility;
using ThreeRingsSharp.XansData;
using ThreeRingsSharp.XansData.Extensions;

namespace ThreeRingsSharp.DataHandlers.AnimationHandlers {
	public static class AnimationConfigHandler {
		internal static string ExportClip { get; set; }
		internal static Action<string, string> ReportExportFailure { get; set; }

		internal static void HandleMapping(ArticulatedConfig.AnimationMapping mapping, List<Model3D> models, ArticulatedConfig source) {
			if (ExportClip != null && mapping.name != ExportClip) return;
			var reference = mapping.animation;
			if (reference == null || !reference.IsFileReference()) return;

			int[] counts = ReportExportFailure == null ? null : models.Select(model => model.Animations.Count).ToArray();
			try {
				if (reference.ResolveFile() is AnimationConfig animation) {
					SKAnimatorToolsProxy.SetProgressState(ProgressBarState.ExtraWork);
					HandleAnimationImplementation(reference, mapping.name, animation, animation.implementation, models, source);
				}
			} catch (Exception error) when (ReportExportFailure != null && !(error is OutOfMemoryException)) {
				// A sequential clip can append tracks before a later component fails.
				for (int i = 0; i < models.Count; i++) {
					var animations = models[i].Animations;
					animations.RemoveRange(counts[i], animations.Count - counts[i]);
				}
				ReportExportFailure(mapping.name, $"{reference.getName()}: {error.Message}");
				XanLogger.WriteLine(error.ToString(), XanLogger.DEBUG);
			} finally {
				SKAnimatorToolsProxy.SetProgressState(ProgressBarState.OK);
			}
		}

		private const string ERR_IMPL_NOT_SUPPORTED = "AnimationConfig type [{0}] is not yet supported!";

		// private const string ERR_PROC_NOT_YET_SUPPORTED = "This Procedural animation [{0}] cannot be loaded yet! Only certain instances of this type work right now.";

		/// <summary>
		/// Handles the given <see cref="AnimationConfig"/> and applies it to the already loaded <see cref="Model3D"/>s.
		/// </summary>
		/// <param name="srcConfig">The ConfigReference that points to this animation.</param>
		/// <param name="name">The name of the animation.</param>
		/// <param name="original">For sequential animations, this is the animation that contains it.</param>
		/// <param name="animationImplementation">The actual implementation of the animation.</param>
		/// <param name="attachToModels">All models that will use this animation.</param>
		/// <param name="source">The ArticulatedConfig that had this animation, which is necessary for scopes.</param>
		public static void HandleAnimationImplementation(ConfigReference srcConfig, string name, AnimationConfig original, AnimationConfig.Implementation animationImplementation, List<Model3D> attachToModels, ArticulatedConfig source) {
			// FileInfo srcFile = new FileInfo(ResourceDirectoryGrabber.ResourceDirectoryPath + srcConfig.getName());
			SKAnimatorToolsProxy.IncrementEnd();
			// Clear out any derived references all the way until we dig down to an original implementation.
			if (animationImplementation is AnimationConfig.Derived derived) {
				animationImplementation = Dereference(derived);
			}
			if (animationImplementation == null)
				throw new InvalidDataException("An animation reference did not resolve to an implementation.");

			object nodeValue = srcConfig.getArguments().get("Node");
			object speedValue = srcConfig.getArguments().get("Speed");
			string argumentProvidedNode = (nodeValue is string node) ? node : null;
			float? argumentProvidedSpeed = (speedValue is float speed) ? (float?)speed : null;
			// Scope scope = original.getAnimationImplementation(null, null, null);



			if (animationImplementation is AnimationConfig.Imported imported) {

				// As OOO says:
				// The transforms for each target, each frame.
				var bind = new Dictionary<string, Transform3D>();
				CollectBindTransforms(source.root, bind);
				var rest = imported.targets.Select(target => bind.TryGetValue(target, out Transform3D transform)
					? transform : new Transform3D()).ToArray();
				Transform3D[][] transforms = imported.getModifiedTransforms(rest);

				// So presumably this means that
				// First dimension is the frame number, second dimension is the transform for each target.
				float fps = imported.rate * (argumentProvidedSpeed ?? imported.speed);
				if (float.IsNaN(fps) || float.IsInfinity(fps) || fps <= 0)
					throw new InvalidDataException("The imported clip has an invalid sample rate.");

				Animation animation = new Animation(name);
				int numIterations = transforms.Length;
				if (imported.skipLastFrame)
					numIterations--;

				SKAnimatorToolsProxy.IncrementEnd(numIterations);
				for (int frameIndex = 0; frameIndex < numIterations; frameIndex++) {
					int sourceFrame = frameIndex;
					Transform3D[] targetFrames = transforms[sourceFrame];
					Animation.Keyframe keyframe = new Animation.Keyframe();
					for (int targetIndex = 0; targetIndex < imported.targets.Length; targetIndex++) {
						string target = imported.targets[targetIndex];
						Transform3D transform = targetFrames[targetIndex];

						if (transform == null) {
							int previous = sourceFrame - 1;
							int next = sourceFrame + 1;
							while (previous >= 0 && transforms[previous][targetIndex] == null) previous--;
							while (next < numIterations && transforms[next][targetIndex] == null) next++;
							if (previous >= 0 && next < numIterations) {
								transform = transforms[previous][targetIndex].lerp(transforms[next][targetIndex],
									(float)(sourceFrame - previous) / (next - previous));
							} else if (previous >= 0) {
								transform = transforms[previous][targetIndex];
							} else {
								transform = next < numIterations ? transforms[next][targetIndex] : rest[targetIndex];
							}
						}

						keyframe.Keys.Add(new Animation.Key {
							Node = target,
							Transform = transform
						});
						keyframe.Time = frameIndex / fps;
					}
					animation.Keyframes.Add(keyframe);
					SKAnimatorToolsProxy.IncrementProgress();
				}

				foreach (Model3D model in attachToModels) {
					model.Animations.Add(animation);
				}

			} else if (animationImplementation is AnimationConfig.Sequential sequential) {
				//AnimationConfig.Implementation[] subs = new AnimationConfig.Implementation[sequential.animations.Length];

				SKAnimatorToolsProxy.IncrementEnd(sequential.animations.Length);
				for (int index = 0; index < sequential.animations.Length; index++) {
					AnimationConfig.ComponentAnimation component = sequential.animations[index];
					HandleAnimationImplementation(srcConfig, name, original, Dereference(component), attachToModels, source);
					SKAnimatorToolsProxy.IncrementProgress();
				}

			} else if (animationImplementation is AnimationConfig.Procedural proc) {

				AnimationConfig.TargetTransform[] targets = proc.transforms;
				Animation animation = new Animation(name);
				float timeIncrement = proc.duration / targets.Length;
				if (argumentProvidedSpeed.HasValue) {
					// new behavior:
					if (argumentProvidedSpeed.Value > 0) {
						timeIncrement /= argumentProvidedSpeed.Value;
					} else if (argumentProvidedSpeed.Value < 0) {
						XanLogger.WriteLine("Speed was negative on a procedural animation, this is not yet supported. Using absolute value of speed... This animation will play backwards relative to what you see in-game!");
						timeIncrement /= -argumentProvidedSpeed.Value;
					}
				}
				int currentFrame = 0;
				// Scope scope = new SimpleReferenceScope(source);
				foreach (AnimationConfig.TargetTransform targetTrs in targets) {
					Transform3DExpression expr = targetTrs.expression;

					for (int bakeNFrames = 0; bakeNFrames < 60; bakeNFrames++) {
						Transform3D transform = expr.Compute(currentFrame);
						if (transform == null) {
							XanLogger.WriteLine("Expression evaluation came out to a null animation! Setting to identity transform.", XanLogger.DEBUG);
							transform = new Transform3D(0);
						}

						Animation.Keyframe keyframe = new Animation.Keyframe();
						for (int targetIndex = 0; targetIndex < targetTrs.targets.Length; targetIndex++) {

							string target = targetTrs.targets[targetIndex];
							if (string.IsNullOrEmpty(target))
								target = argumentProvidedNode;
							if (bakeNFrames == 0) XanLogger.WriteLine("Animation target node: " + target, color: Color.Blue);
							keyframe.Keys.Add(new Animation.Key {
								Node = target,
								Transform = transform
							});
							keyframe.Time = currentFrame * timeIncrement;
						}
						animation.Keyframes.Add(keyframe);
						currentFrame++;
					}
				}

				foreach (Model3D model in attachToModels) {
					model.Animations.Add(animation);
				}
			} else {
				XanLogger.WriteLine(string.Format(ERR_IMPL_NOT_SUPPORTED, animationImplementation.GetType().Name), color: Color.DarkGoldenrod);
			}

			SKAnimatorToolsProxy.IncrementProgress();
		}

		/// <summary>
		/// Takes in a derived animation implementation and resolves its references until it gets to a non-derived type.<para/>
		/// This will also handle if the reference is a <see cref="AnimationConfig.ComponentAnimation"/>.
		/// </summary>
		/// <param name="derived">The derived animation implementation to get a real animation from.</param>
		/// <returns></returns>
		private static void CollectBindTransforms(ArticulatedConfig.Node node, Dictionary<string, Transform3D> bind) {
			if (!string.IsNullOrEmpty(node.name)) bind[node.name] = node.transform;
			foreach (var child in node.children) CollectBindTransforms(child, bind);
		}

		private static AnimationConfig.Implementation Dereference(AnimationConfig.Derived derived) {
			if (!derived.animation.IsFileReference()) {
				XanLogger.WriteLine("Cannot access animations from configs yet. This requires a direct file reference.", XanLogger.DEBUG, System.Drawing.Color.Orange);
				return null;
			}
			return FinalDereference(derived.animation);
		}

		/// <summary>
		/// Takes in a derived animation implementation and resolves its references until it gets to a non-derived type.<para/>
		/// This will also handle if the reference is a <see cref="AnimationConfig.Derived"/>.
		/// </summary>
		/// <param name="component">The component animation instance to get a real animation from.</param>
		/// <returns></returns>
		private static AnimationConfig.Implementation Dereference(AnimationConfig.ComponentAnimation component) {
			if (!component.animation.IsFileReference()) {
				XanLogger.WriteLine("Cannot access animations from configs yet. This requires a direct file reference.", XanLogger.DEBUG, System.Drawing.Color.Orange);
				return null;
			}
			return FinalDereference(component.animation);
		}


#pragma warning disable CS0419 // Ambiguous reference in cref attribute
		/// <summary>
		/// A helper method for the two <see cref="Dereference"/> methods that takes in a Clyde object which is expected to be an animation of any type and resolves its refs.
		/// </summary>
		/// <param name="animationRef">A <see cref="ConfigReference"/> pointing to an animation.</param>
		/// <returns></returns>
		private static AnimationConfig.Implementation FinalDereference(ConfigReference animationRef) {
			object animationObj = animationRef.ResolveFile();
			if (animationObj is AnimationConfig animation) {
				AnimationConfig.Implementation impl = animation.implementation;
				if (impl is AnimationConfig.Derived newDerived) {
					return Dereference(newDerived);
				} else {
					return impl;
				}
			} else if (animationObj is AnimationConfig.ComponentAnimation newComponent) {
				return Dereference(newComponent);
			} else {
				XanLogger.WriteLine(string.Format(ERR_IMPL_NOT_SUPPORTED, animationObj.GetType().Name), color: Color.DarkGoldenrod);
				return null;
			}
		}

	}
}
