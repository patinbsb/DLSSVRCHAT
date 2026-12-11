using System.Collections.Generic;
using UnityEngine;
using VRC.SDKBase;

namespace DLSSVRCHAT
{
    /// <summary>
    /// Drop-in configuration marker for DLSSVRCHAT Rig.prefab.
    /// Implements IEditorOnly so it is automatically stripped before VRChat upload (zero runtime scripts).
    /// </summary>
    [DisallowMultipleComponent]
    [AddComponentMenu("DLSSVRCHAT/DLSSVRCHAT Config")]
    public class DLSSVRCHATConfig : MonoBehaviour, IEditorOnly
    {
        [Header("Own-Body Trail Protection (Non-Destructive)")]
        [Tooltip("At avatar build/upload time, clones your avatar's materials in memory and sets 6-bit stencil magic 180/252 (preserving bits 0..1 for eye-through-hair effects) so moving hands/arms stay trail-free. Never modifies original material files on disk.")]
        public bool enableOwnBodyStencil = true;

        [Tooltip("Optional renderers to exclude from automatic own-body stencil patching (e.g. custom world-space props or overlays).")]
        public List<Renderer> excludeRenderers = new List<Renderer>();
    }
}
