using System;
using System.Collections.Generic;
using System.Linq;
using nadena.dev.ndmf;
using UnityEngine;
using UnityEngine.Animations;
using VRC.SDK3.Avatars.Components;

[assembly: ExportsPlugin(typeof(DLSSVRCHAT.Editor.DLSSVRCHATNDMFPlugin))]

namespace DLSSVRCHAT.Editor
{
    /// <summary>
    /// Non-destructive NDMF build pass for DLSSVRCHAT Rig.prefab.
    /// Runs after Modular Avatar merges outfits and moves the rig under the Head bone:
    /// 1. Aligns the rig's local position to the avatar's ViewPosition (centering the 4m quad bounds on the eyes).
    /// 2. Clones avatar materials in memory (never touching disk assets) and patches 6-bit stencil magic 180/252
    ///    while preserving bits 0..1 for anime eye-through-hair effects.
    /// 3. Sets DLSSVRCHAT Stencil Reader's queue right after the highest patched avatar material queue.
    /// 4. Removes DLSSVRCHATConfig cleanly before upload.
    /// </summary>
    public class DLSSVRCHATNDMFPlugin : Plugin<DLSSVRCHATNDMFPlugin>
    {
        public override string QualifiedName => "com.dlssvrchat.avatar";
        public override string DisplayName => "DLSSVRCHAT Avatar Setup";

        private const int StencilMagic = 180;      // 0xB4 (bits 2..7)
        private const int StencilWriteMask = 252;  // 0xFC (preserves bits 0..1)
        private const int OpaqueQueueClamp = 2499;

        protected override void Configure()
        {
            InPhase(BuildPhase.Transforming)
                .AfterPlugin("nadena.dev.modular-avatar")
                .Run("Apply DLSSVRCHAT Own-Body Stencil & View Alignment", Execute);
        }

        private static void Execute(BuildContext ctx)
        {
            var configs = ctx.AvatarRootObject.GetComponentsInChildren<DLSSVRCHATConfig>(true);
            if (configs == null || configs.Length == 0)
                return;

            var config = configs[0];
            var rigRoot = config.transform;

            AlignRigToViewPosition(ctx, rigRoot);

            int maxPatchedQueue = OpaqueQueueClamp;
            int patchedCount = 0;
            int skippedCount = 0;

            if (config.enableOwnBodyStencil)
            {
                var excluded = new HashSet<Renderer>(
                    (config.excludeRenderers ?? new List<Renderer>()).Where(r => r != null));
                var materialClones = new Dictionary<Material, Material>();

                foreach (var renderer in ctx.AvatarRootObject.GetComponentsInChildren<Renderer>(true))
                {
                    if (renderer == null) continue;
                    if (renderer.transform.IsChildOf(rigRoot)) continue;
                    if (excluded.Contains(renderer)) continue;
                    if (renderer is ParticleSystemRenderer || renderer is TrailRenderer || renderer is LineRenderer) continue;

                    var mats = renderer.sharedMaterials;
                    if (mats == null || mats.Length == 0) continue;

                    bool anyChanged = false;
                    for (int i = 0; i < mats.Length; i++)
                    {
                        var orig = mats[i];
                        if (orig == null) continue;

                        if (materialClones.TryGetValue(orig, out var cached))
                        {
                            if (cached != orig)
                            {
                                mats[i] = cached;
                                anyChanged = true;
                            }
                            continue;
                        }

                        var patched = TryCreateStencilClone(ctx, orig);
                        materialClones[orig] = patched ?? orig;
                        if (patched != null)
                        {
                            mats[i] = patched;
                            anyChanged = true;
                            patchedCount++;
                            if (patched.renderQueue > maxPatchedQueue)
                                maxPatchedQueue = patched.renderQueue;
                        }
                        else
                        {
                            skippedCount++;
                        }
                    }

                    if (anyChanged)
                        renderer.sharedMaterials = mats;
                }
            }

            UpdateStencilReaderQueue(ctx, rigRoot, Mathf.Max(2500, maxPatchedQueue + 1));

            foreach (var c in configs)
            {
                if (c != null)
                    UnityEngine.Object.DestroyImmediate(c);
            }

            Debug.Log($"[DLSSVRCHAT] Built avatar '{ctx.AvatarRootObject.name}': patched {patchedCount} material(s) (skipped {skippedCount} without stencil properties), Stencil Reader queue = {Mathf.Max(2500, maxPatchedQueue + 1)}.");
        }

        private static void AlignRigToViewPosition(BuildContext ctx, Transform rigRoot)
        {
            var desc = ctx.AvatarRootObject.GetComponent<VRCAvatarDescriptor>();
            var anim = ctx.AvatarRootObject.GetComponent<Animator>();
            Transform head = anim != null ? anim.GetBoneTransform(HumanBodyBones.Head) : null;

            if (head != null && rigRoot.IsChildOf(head))
            {
                Debug.LogWarning("[DLSSVRCHAT] DLSSVRCHAT Rig is parented under the Head bone! VRChat scales the local player's Head bone to (0,0,0) in first-person, which will hide the carrier. Drag DLSSVRCHAT Rig onto the AVATAR ROOT instead.");
            }

            if (desc != null)
            {
                rigRoot.position = ctx.AvatarRootObject.transform.TransformPoint(desc.ViewPosition);
                rigRoot.rotation = ctx.AvatarRootObject.transform.rotation;
            }
            rigRoot.localScale = Vector3.one;

            // Follow Head position & rotation via ParentConstraint WITHOUT parenting under Head
            // (so VRChat's local-player Head bone (0,0,0) scale never shrinks the 4m carrier bounds).
            if (head != null && !rigRoot.IsChildOf(head))
            {
                var pc = rigRoot.GetComponent<ParentConstraint>();
                if (pc == null) pc = rigRoot.gameObject.AddComponent<ParentConstraint>();
                while (pc.sourceCount > 0) pc.RemoveSource(0);
                pc.AddSource(new ConstraintSource { sourceTransform = head, weight = 1f });
                pc.SetTranslationOffset(0, Quaternion.Inverse(head.rotation) * (rigRoot.position - head.position));
                pc.SetRotationOffset(0, (Quaternion.Inverse(head.rotation) * rigRoot.rotation).eulerAngles);
                pc.translationAxis = Axis.X | Axis.Y | Axis.Z;
                pc.rotationAxis = Axis.X | Axis.Y | Axis.Z;
                pc.weight = 1f;
                pc.locked = true;
                pc.constraintActive = true;
            }
        }

        private static Material TryCreateStencilClone(BuildContext ctx, Material orig)
        {
            if (orig.shader == null) return null;

            var copy = new Material(orig) { name = orig.name + " (DLSSVRCHAT Stencil)" };

            // Unlock locked Poiyomi shaders cleanly in memory so stencil properties can be updated.
            if (copy.shader.name.StartsWith("Hidden/Locked", StringComparison.Ordinal))
            {
                Shader unlocked = null;
                string guid = copy.GetTag("OriginalShaderGUID", false, "");
                if (!string.IsNullOrEmpty(guid))
                {
                    string path = UnityEditor.AssetDatabase.GUIDToAssetPath(guid);
                    if (!string.IsNullOrEmpty(path))
                        unlocked = UnityEditor.AssetDatabase.LoadAssetAtPath<Shader>(path);
                }
                if (unlocked == null)
                {
                    string shaderName = copy.GetTag("OriginalShader", false, "");
                    if (!string.IsNullOrEmpty(shaderName))
                        unlocked = Shader.Find(shaderName);
                }
                if (unlocked == null)
                {
                    UnityEngine.Object.DestroyImmediate(copy);
                    return null;
                }
                int q = copy.renderQueue;
                copy.shader = unlocked;
                copy.renderQueue = q;
                copy.SetOverrideTag("OriginalShader", "");
                copy.SetOverrideTag("OriginalShaderGUID", "");
            }

            bool isPoi = copy.HasProperty("_StencilPassOp");
            bool isLilOrStd = copy.HasProperty("_StencilPass");
            if (!isPoi && !isLilOrStd)
            {
                UnityEngine.Object.DestroyImmediate(copy);
                return null;
            }

            PatchStencilProperties(
                copy,
                compProp: isPoi ? "_StencilCompareFunction" : "_StencilComp",
                passProp: isPoi ? "_StencilPassOp" : "_StencilPass",
                failProp: isPoi ? "_StencilFailOp" : "_StencilFail",
                zfailProp: isPoi ? "_StencilZFailOp" : "_StencilZFail",
                refProp: "_StencilRef",
                readMaskProp: "_StencilReadMask",
                writeMaskProp: "_StencilWriteMask",
                typeProp: isPoi ? "_StencilType" : null);

            // Also patch lilToon outline stencil pass if present.
            if (copy.HasProperty("_OutlineStencilPass") && copy.HasProperty("_OutlineStencilRef"))
            {
                PatchStencilProperties(
                    copy,
                    compProp: "_OutlineStencilComp",
                    passProp: "_OutlineStencilPass",
                    failProp: "_OutlineStencilFail",
                    zfailProp: "_OutlineStencilZFail",
                    refProp: "_OutlineStencilRef",
                    readMaskProp: "_OutlineStencilReadMask",
                    writeMaskProp: "_OutlineStencilWriteMask",
                    typeProp: null);
            }

            if (copy.renderQueue <= 2500)
                copy.renderQueue = OpaqueQueueClamp;

            ctx.AssetSaver.SaveAsset(copy);
            return copy;
        }

        private static void PatchStencilProperties(
            Material mat,
            string compProp, string passProp, string failProp, string zfailProp,
            string refProp, string readMaskProp, string writeMaskProp, string typeProp)
        {
            int oldComp = mat.HasProperty(compProp) ? Mathf.RoundToInt(mat.GetFloat(compProp)) : 0;
            int oldPass = mat.HasProperty(passProp) ? Mathf.RoundToInt(mat.GetFloat(passProp)) : 0;
            int oldRef = mat.HasProperty(refProp) ? Mathf.RoundToInt(mat.GetFloat(refProp)) : 0;
            int oldReadMask = mat.HasProperty(readMaskProp) ? Mathf.RoundToInt(mat.GetFloat(readMaskProp)) : 255;
            int oldWriteMask = mat.HasProperty(writeMaskProp) ? Mathf.RoundToInt(mat.GetFloat(writeMaskProp)) : 255;

            int lowBits = (oldComp > 1) ? (oldRef & 3) : 0;
            if (mat.HasProperty(refProp)) mat.SetInt(refProp, StencilMagic | lowBits);

            int writeMask = (oldComp > 1 && oldPass == 2) ? (StencilWriteMask | (oldWriteMask & 3)) : StencilWriteMask;
            if (mat.HasProperty(writeMaskProp)) mat.SetInt(writeMaskProp, writeMask);

            if (mat.HasProperty(readMaskProp)) mat.SetInt(readMaskProp, (oldComp > 1) ? (oldReadMask & 3) : 255);

            int newComp = (oldComp > 1 && oldComp != 8) ? oldComp : 8; // Always (8) unless preserving existing eye/hair test
            if (mat.HasProperty(compProp)) mat.SetFloat(compProp, newComp);
            if (mat.HasProperty(passProp)) mat.SetFloat(passProp, 2); // Replace (2)
            if (mat.HasProperty(failProp)) mat.SetFloat(failProp, 0); // Keep (0)
            if (mat.HasProperty(zfailProp)) mat.SetFloat(zfailProp, 0);
            if (!string.IsNullOrEmpty(typeProp) && mat.HasProperty(typeProp)) mat.SetFloat(typeProp, 0);
        }

        private static void UpdateStencilReaderQueue(BuildContext ctx, Transform rigRoot, int queue)
        {
            var readerTr = rigRoot.Find("DLSSVRCHAT Stencil Reader");
            if (readerTr == null) return;
            var r = readerTr.GetComponent<MeshRenderer>();
            if (r == null || r.sharedMaterial == null) return;

            var matCopy = new Material(r.sharedMaterial)
            {
                name = r.sharedMaterial.name + " (Built)",
                renderQueue = queue
            };
            ctx.AssetSaver.SaveAsset(matCopy);
            r.sharedMaterial = matCopy;
        }
    }
}
