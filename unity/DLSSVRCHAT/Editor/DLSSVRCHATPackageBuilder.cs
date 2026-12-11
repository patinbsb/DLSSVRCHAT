using System;
using System.IO;
using nadena.dev.modular_avatar.core;
using UnityEditor;
using UnityEditor.Animations;
using UnityEngine;
using VRC.SDK3.Avatars.Components;
using VRC.SDK3.Avatars.ScriptableObjects;

namespace DLSSVRCHAT.Editor
{
    /// <summary>
    /// Builds the self-contained Modular Avatar drop-in prefab (`Assets/DLSSVRCHAT/DLSSVRCHAT Rig.prefab`)
    /// and exports a clean, portable `.unitypackage` with zero legacy or avatar-specific assets.
    /// </summary>
    public static class DLSSVRCHATPackageBuilder
    {
        public const string Root = "Assets/DLSSVRCHAT";
        public const string Generated = Root + "/Generated";
        public const string PrefabPath = Root + "/DLSSVRCHAT Rig.prefab";

        public const string RigName = "DLSSVRCHAT Rig";
        public const string CarrierName = "DLSSVRCHAT Carrier";
        public const string LightName = "DLSSVRCHAT Depth Light";
        public const string CasterName = "DLSSVRCHAT Depth Caster";
        public const string StampName = "DLSSVRCHAT World Stamp";
        public const string StencilReaderName = "DLSSVRCHAT Stencil Reader";

        public const string ParameterName = "DLSSVRCHATEnabled";
        public const string LayerName = "DLSSVRCHAT";
        public const int OwnAvatarLayer = 10;
        public const int MirrorReflectionLayer = 18;
        public const int StencilMagic = 180;
        public const int StencilReadMask = 252;

        private static T SaveOrUpdateAsset<T>(string path, T created) where T : UnityEngine.Object
        {
            var existing = AssetDatabase.LoadAssetAtPath<T>(path);
            if (existing != null)
            {
                EditorUtility.CopySerialized(created, existing);
                UnityEngine.Object.DestroyImmediate(created, true);
                EditorUtility.SetDirty(existing);
                return existing;
            }
            AssetDatabase.CreateAsset(created, path);
            return created;
        }

        private static int GfMultiply(int a, int b)
        {
            int p = 0;
            for (int n = 0; n < 8; n++)
            {
                if ((b & 1) != 0) p ^= a;
                b >>= 1;
                a <<= 1;
                if ((a & 256) != 0) a ^= 0x11d;
            }
            return p;
        }

        private static void GenerateRsTables(out Texture2D parity, out Texture2D multiply)
        {
            var generator = new int[17];
            generator[0] = 1;
            int root = 1;
            for (int n = 0; n < 16; n++)
            {
                var old = (int[])generator.Clone();
                Array.Clear(generator, 0, 17);
                for (int k = 0; k <= n; k++)
                {
                    generator[k] ^= old[k];
                    generator[k + 1] ^= GfMultiply(old[k], root);
                }
                root = GfMultiply(root, 2);
            }

            var pixels = new Color32[239 * 16];
            for (int col = 0; col < 239; col++)
            {
                var code = new int[255];
                code[col] = 1;
                for (int k = 0; k < 239; k++)
                {
                    int val = code[k];
                    for (int j = 1; j <= 16; j++)
                        code[k + j] ^= GfMultiply(generator[j], val);
                }
                for (int row = 0; row < 16; row++)
                    pixels[row * 239 + col] = new Color32((byte)code[239 + row], 0, 0, 255);
            }

            var p = new Texture2D(239, 16, TextureFormat.RGBA32, false, true)
            {
                name = "DLSSVRCHAT RS Parity",
                filterMode = FilterMode.Point,
                wrapMode = TextureWrapMode.Clamp
            };
            p.SetPixels32(pixels);
            p.Apply(false, false);
            parity = SaveOrUpdateAsset(Generated + "/RsParity.asset", p);

            var m = new Texture2D(256, 256, TextureFormat.R8, false, true)
            {
                name = "DLSSVRCHAT GF256 Products",
                filterMode = FilterMode.Point,
                wrapMode = TextureWrapMode.Clamp
            };
            var products = new byte[256 * 256];
            for (int b = 0; b < 256; b++)
                for (int a = 0; a < 256; a++)
                    products[b * 256 + a] = (byte)GfMultiply(a, b);
            m.LoadRawTextureData(products);
            m.Apply(false, false);
            multiply = SaveOrUpdateAsset(Generated + "/RsMultiply.asset", m);
        }

        private static AnimationClip BuildClip(string clipName, string fileName, bool on)
        {
            var clip = new AnimationClip { name = clipName, frameRate = 60 };
            void SetEnabled(string relPath, Type compType)
            {
                AnimationUtility.SetEditorCurve(
                    clip,
                    EditorCurveBinding.FloatCurve(relPath, compType, "m_Enabled"),
                    AnimationCurve.Constant(0f, 1f / 60f, on ? 1f : 0f));
            }
            // Paths are relative to `DLSSVRCHAT Rig` (MA Merge Animator pathMode = Relative).
            SetEnabled(CarrierName, typeof(MeshRenderer));
            SetEnabled(LightName, typeof(Light));
            SetEnabled(CasterName, typeof(MeshRenderer));
            SetEnabled(StampName, typeof(MeshRenderer));
            SetEnabled(StencilReaderName, typeof(MeshRenderer));
            return SaveOrUpdateAsset(Generated + "/" + fileName, clip);
        }

        private static MeshRenderer CreateDisabledQuad(Transform parent, string name, int layer, Material mat, Mesh mesh)
        {
            var go = new GameObject(name, typeof(MeshFilter), typeof(MeshRenderer));
            go.transform.SetParent(parent, false);
            go.layer = layer;
            go.GetComponent<MeshFilter>().sharedMesh = mesh;
            var r = go.GetComponent<MeshRenderer>();
            r.sharedMaterial = mat;
            r.enabled = false;
            r.shadowCastingMode = UnityEngine.Rendering.ShadowCastingMode.Off;
            r.receiveShadows = false;
            r.lightProbeUsage = UnityEngine.Rendering.LightProbeUsage.Off;
            r.reflectionProbeUsage = UnityEngine.Rendering.ReflectionProbeUsage.Off;
            return r;
        }

        [MenuItem("Tools/DLSSVRCHAT/1. Build Drop-In Modular Avatar Prefab")]
        public static void BuildPrefab()
        {
            Directory.CreateDirectory(Generated);
            AssetDatabase.Refresh();

            var carrierShader = Shader.Find("DLSSVRCHAT/Carrier D4N1");
            var casterShader = Shader.Find("DLSSVRCHAT/Depth Caster");
            var stampShader = Shader.Find("DLSSVRCHAT/World Stamp");
            var readerShader = Shader.Find("DLSSVRCHAT/Stencil Reader");

            if (carrierShader == null || !carrierShader.isSupported) throw new InvalidOperationException("Missing/unsupported shader: DLSSVRCHAT/Carrier D4N1");
            if (casterShader == null || !casterShader.isSupported) throw new InvalidOperationException("Missing/unsupported shader: DLSSVRCHAT/Depth Caster");
            if (stampShader == null || !stampShader.isSupported) throw new InvalidOperationException("Missing/unsupported shader: DLSSVRCHAT/World Stamp");
            if (readerShader == null || !readerShader.isSupported) throw new InvalidOperationException("Missing/unsupported shader: DLSSVRCHAT/Stencil Reader");

            // 1. Clip-space quad mesh (4m cube bounds around head: never culled locally, keeps avatar bounds rank green).
            var quadMesh = new Mesh { name = "DLSSVRCHAT Clip Quad" };
            quadMesh.vertices = new[] { new Vector3(-1, -1, 0), new Vector3(1, -1, 0), new Vector3(1, 1, 0), new Vector3(-1, 1, 0) };
            quadMesh.triangles = new[] { 0, 1, 2, 0, 2, 3 };
            quadMesh.bounds = new Bounds(Vector3.zero, Vector3.one * 4f);
            quadMesh = SaveOrUpdateAsset(Generated + "/Quad.asset", quadMesh);

            // 2. Reed-Solomon lookup textures & materials.
            GenerateRsTables(out var rsParity, out var rsMultiply);

            var carrierMat = SaveOrUpdateAsset(Generated + "/CarrierD4N1.mat", new Material(carrierShader));
            carrierMat.shader = carrierShader;
            carrierMat.SetTexture("_RsParity", rsParity);
            carrierMat.SetTexture("_RsMultiply", rsMultiply);
            carrierMat.SetFloat("_TestEye", -1f);
            carrierMat.renderQueue = 5000;
            EditorUtility.SetDirty(carrierMat);

            var casterMat = SaveOrUpdateAsset(Generated + "/DepthCaster.mat", new Material(casterShader));
            casterMat.shader = casterShader;
            EditorUtility.SetDirty(casterMat);

            var stampMat = SaveOrUpdateAsset(Generated + "/WorldStampD4.mat", new Material(stampShader));
            stampMat.shader = stampShader;
            stampMat.renderQueue = 2501;
            EditorUtility.SetDirty(stampMat);

            var readerMat = SaveOrUpdateAsset(Generated + "/StencilReaderD4.mat", new Material(readerShader));
            readerMat.shader = readerShader;
            readerMat.SetFloat("_Code", 2f);
            readerMat.SetFloat("_Bit", StencilMagic);
            readerMat.SetFloat("_ReadMask", StencilReadMask);
            readerMat.renderQueue = 2500;
            EditorUtility.SetDirty(readerMat);

            // 3. Minimal FX Animator Controller (merged via MA Merge Animator with matchAvatarWriteDefaults = true).
            var onClip = BuildClip("DLSSVRCHAT On", "DLSSVRCHAT_On.anim", true);
            var offClip = BuildClip("DLSSVRCHAT Off", "DLSSVRCHAT_Off.anim", false);

            string fxPath = Generated + "/DLSSVRCHAT_FX.controller";
            if (AssetDatabase.LoadAssetAtPath<AnimatorController>(fxPath) != null)
                AssetDatabase.DeleteAsset(fxPath);
            var controller = AnimatorController.CreateAnimatorControllerAtPath(fxPath);
            controller.AddParameter(ParameterName, AnimatorControllerParameterType.Bool);
            controller.AddParameter("IsLocal", AnimatorControllerParameterType.Bool);
            // Replace default Base Layer with our clean DLSSVRCHAT layer.
            var layers = controller.layers;
            layers[0].name = LayerName;
            layers[0].defaultWeight = 1f;
            var sm = layers[0].stateMachine;
            var offState = sm.AddState("DLSSVRCHAT Off");
            offState.motion = offClip;
            offState.writeDefaultValues = true;
            sm.defaultState = offState;

            var onState = sm.AddState("DLSSVRCHAT On");
            onState.motion = onClip;
            onState.writeDefaultValues = true;

            AnimatorStateTransition AddAny(AnimatorState dst)
            {
                var t = sm.AddAnyStateTransition(dst);
                t.duration = 0f;
                t.hasExitTime = false;
                t.canTransitionToSelf = false;
                return t;
            }
            var toOn = AddAny(onState);
            toOn.AddCondition(AnimatorConditionMode.If, 0f, ParameterName);
            toOn.AddCondition(AnimatorConditionMode.If, 0f, "IsLocal");

            AddAny(offState).AddCondition(AnimatorConditionMode.IfNot, 0f, ParameterName);
            AddAny(offState).AddCondition(AnimatorConditionMode.IfNot, 0f, "IsLocal");

            controller.layers = layers;
            EditorUtility.SetDirty(controller);

            // 4. Optional Expressions Menu toggle asset (installed via MA Menu Installer).
            var menu = ScriptableObject.CreateInstance<VRCExpressionsMenu>();
            menu.controls.Add(new VRCExpressionsMenu.Control
            {
                name = "DLSSVRCHAT",
                type = VRCExpressionsMenu.Control.ControlType.Toggle,
                parameter = new VRCExpressionsMenu.Control.Parameter { name = ParameterName },
                value = 1f
            });
            menu = SaveOrUpdateAsset(Generated + "/DLSSVRCHAT_Menu.asset", menu);

            // 5. Assemble the self-contained drop-in Prefab.
            // IMPORTANT: Do NOT use ModularAvatarBoneProxy(Head) to parent under the Head bone!
            // In VRChat, the local player's Head bone is scaled to (0,0,0) in first-person ("HeadChop"),
            // which collapses any child renderer's bounds to zero and frustum-culls the Carrier quad.
            // Instead, DLSSVRCHAT Rig stays at Avatar Root and DLSSVRCHATNDMFPlugin attaches a
            // ParentConstraint targeting Head (position + rotation only, never inheriting Head's zero scale).
            var rig = new GameObject(RigName);
            try
            {
                rig.AddComponent<DLSSVRCHATConfig>();

                var mergeAnim = rig.AddComponent<ModularAvatarMergeAnimator>();
                mergeAnim.animator = controller;
                mergeAnim.layerType = VRCAvatarDescriptor.AnimLayerType.FX;
                mergeAnim.pathMode = MergeAnimatorPathMode.Relative;
                mergeAnim.matchAvatarWriteDefaults = true;
                mergeAnim.deleteAttachedAnimator = true;

                var maParams = rig.AddComponent<ModularAvatarParameters>();
                maParams.parameters.Add(new ParameterConfig
                {
                    nameOrPrefix = ParameterName,
                    syncType = ParameterSyncType.Bool,
                    localOnly = true,
                    saved = false,
                    defaultValue = 0f,
                    hasExplicitDefaultValue = true
                });

                var menuInstaller = rig.AddComponent<ModularAvatarMenuInstaller>();
                menuInstaller.menuToAppend = menu;

                // 5 lean runtime child objects (ALL disabled by default).
                CreateDisabledQuad(rig.transform, CarrierName, 0, carrierMat, quadMesh);

                var lightGo = new GameObject(LightName, typeof(Light));
                lightGo.transform.SetParent(rig.transform, false);
                lightGo.transform.localRotation = Quaternion.Euler(60f, 30f, 0f);
                var light = lightGo.GetComponent<Light>();
                light.type = LightType.Directional;
                light.intensity = 0.001f;
                light.color = Color.black;
                light.shadows = LightShadows.Hard;
                light.shadowStrength = 1f;
                light.renderMode = LightRenderMode.ForcePixel;
                light.cullingMask = (1 << OwnAvatarLayer) | (1 << MirrorReflectionLayer);
                light.shadowResolution = UnityEngine.Rendering.LightShadowResolution.Low;
                light.enabled = false;

                var caster = CreateDisabledQuad(rig.transform, CasterName, OwnAvatarLayer, casterMat, quadMesh);
                caster.transform.localPosition = new Vector3(0f, 0f, 0.4f);
                caster.transform.localScale = Vector3.one * 0.05f;
                caster.shadowCastingMode = UnityEngine.Rendering.ShadowCastingMode.ShadowsOnly;

                CreateDisabledQuad(rig.transform, StampName, OwnAvatarLayer, stampMat, quadMesh);
                CreateDisabledQuad(rig.transform, StencilReaderName, OwnAvatarLayer, readerMat, quadMesh);

                PrefabUtility.SaveAsPrefabAsset(rig, PrefabPath);
                AssetDatabase.SaveAssets();
                AssetDatabase.Refresh();
                Debug.Log("[DLSSVRCHAT] Built drop-in Modular Avatar prefab cleanly: " + PrefabPath);
            }
            finally
            {
                UnityEngine.Object.DestroyImmediate(rig);
            }
        }

        [MenuItem("Tools/DLSSVRCHAT/2. Export Portable UnityPackage")]
        public static void ExportPackageInteractive()
        {
            BuildPrefab();
            string savePath = EditorUtility.SaveFilePanel(
                "Export DLSSVRCHAT Modular Avatar Package",
                "",
                "DLSSVRCHAT-Avatar-v1.0.0.unitypackage",
                "unitypackage");
            if (string.IsNullOrEmpty(savePath)) return;
            ExportPackageTo(savePath);
        }

        public static void ExportPackageTo(string outputPath)
        {
            BuildPrefab();
            string dir = Path.GetDirectoryName(outputPath);
            if (!string.IsNullOrEmpty(dir)) Directory.CreateDirectory(dir);
            AssetDatabase.ExportPackage(
                new[] { Root },
                outputPath,
                ExportPackageOptions.Recurse);
            Debug.Log("[DLSSVRCHAT] Exported clean portable UnityPackage: " + outputPath);
        }
    }
}
