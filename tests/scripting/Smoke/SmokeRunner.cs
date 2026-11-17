using System;
using System.IO;
using System.Reflection;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Runtime.Loader;

namespace Smoke;

/// <summary>
/// Entry points resolved by the native host through
/// load_assembly_and_get_function_pointer. Every method is static, public, and
/// marked [UnmanagedCallersOnly] with the C ABI's __cdecl convention.
/// </summary>
public static class SmokeRunner
{
    /// <summary>Trivial round trip: the native test expects 42.</summary>
    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    public static int Run()
    {
        return 42;
    }

    /// <summary>
    /// Loads this same assembly into a collectible AssemblyLoadContext, touches
    /// a type from it, unloads the context, and forces collection. Returns 0
    /// when the unloaded assembly was reclaimed, 2 when it was still alive
    /// after the bounded loop, and a negative value if loading failed.
    /// </summary>
    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    public static int CollectibleLoadContextSmoke()
    {
        try
        {
            string? assemblyPath = typeof(SmokeRunner).Assembly.Location;
            if (string.IsNullOrEmpty(assemblyPath) || !File.Exists(assemblyPath))
            {
                return -2;
            }

            byte[] image = File.ReadAllBytes(assemblyPath);
            var context = new AssemblyLoadContext("Smoke.Collectible", isCollectible: true);
            WeakReference reference = LoadProbe(context, image);

            context.Unload();
            for (int attempt = 0; attempt < 10 && reference.IsAlive; ++attempt)
            {
                GC.Collect();
                GC.WaitForPendingFinalizers();
                GC.Collect();
            }

            return reference.IsAlive ? 2 : 0;
        }
        catch
        {
            return -1;
        }
    }

    // NoInlining keeps the Assembly local scoped to this frame; only the weak
    // reference escapes, which is what makes the unload observable.
    [MethodImpl(MethodImplOptions.NoInlining)]
    private static WeakReference LoadProbe(AssemblyLoadContext context, byte[] image)
    {
        using var stream = new MemoryStream(image, writable: false);
        Assembly assembly = context.LoadFromStream(stream);
        _ = assembly.GetType("Smoke.CollectibleProbe", throwOnError: true);
        return new WeakReference(assembly);
    }
}
