using System;
using System.Collections.Generic;
using System.IO;
using System.Reflection;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Runtime.Loader;
using System.Text;

using Whale.Scripting.Generated;

namespace Whale.Gameplay;

/// <summary>
/// Native-facing bootstrap for the gameplay runtime. The native host resolves
/// <see cref="Initialize"/> once through hostfxr; everything after that goes
/// through the callback table, so no per-frame reflection or marshalling
/// attribute lookup happens.
/// </summary>
public static unsafe class GameplayBootstrap
{
    private const int Ok = 0;
    private const int InvalidArgument = -1;
    private const int NotFound = -2;
    private const int NotReady = -5;
    private const int ScriptError = -6;
    private const int AbiMismatch = -7;
    // The collectible ALC outlived the unload attempt. Mirrors
    // WHALE_SCRIPT_UNLOAD_PENDING in ScriptApi.h; status codes travel through the
    // existing error buffer, so the export table layout is unchanged.
    private const int UnloadPending = -9;

    [ThreadStatic]
    private static string? _lastError;

    private static readonly Dictionary<int, ScriptGeneration> Generations = new();
    private static int _nextGeneration = 1;

    /// <summary>
    /// Fills the native-owned callback table. Called through hostfxr as an
    /// [UnmanagedCallersOnly] entry point, which is why it cannot throw.
    /// </summary>
    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    public static int Initialize(GameplayExports* exports, uint capacity)
    {
        try
        {
            if (exports == null || capacity < (uint)sizeof(GameplayExports))
            {
                _lastError = "native gameplay export table is too small";
                return InvalidArgument;
            }

            *exports = new GameplayExports
            {
                StructSize = (uint)sizeof(GameplayExports),
                AbiVersion = NativeAbi.Version,
                AbiHash = NativeAbi.Hash,
                LoadGeneration = &LoadGeneration,
                Create = &Create,
                Update = &Update,
                DestroyGeneration = &DestroyGeneration,
                GenerationInfo = &GenerationInfo,
                LastError = &CopyLastError,
            };
            _lastError = null;
            return Ok;
        }
        catch (Exception exception)
        {
            _lastError = exception.ToString();
            return ScriptError;
        }
    }

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static int LoadGeneration(byte* assemblyPath, byte* typeName, ulong expectedAbiHash,
        ulong expectedManifestHash, int* outGeneration, byte* error, int errorCapacity)
    {
        try
        {
            if (outGeneration != null)
            {
                *outGeneration = -1;
            }
            if (assemblyPath == null || typeName == null || outGeneration == null)
            {
                return Fail(InvalidArgument, "assembly path, type name, and out generation are required",
                    error, errorCapacity);
            }

            // Both identity checks run before any managed script code loads.
            if (expectedAbiHash != NativeAbi.Hash)
            {
                return Fail(AbiMismatch,
                    $"script ABI hash mismatch: managed 0x{NativeAbi.Hash:x16}, caller 0x{expectedAbiHash:x16}",
                    error, errorCapacity);
            }
            if (expectedManifestHash != Bindings.ManifestHash)
            {
                return Fail(AbiMismatch,
                    $"binding manifest hash mismatch: managed 0x{Bindings.ManifestHash:x16}, caller 0x{expectedManifestHash:x16}",
                    error, errorCapacity);
            }

            string? path = Marshal.PtrToStringUTF8((IntPtr)assemblyPath);
            string? requestedType = Marshal.PtrToStringUTF8((IntPtr)typeName);
            if (string.IsNullOrEmpty(path) || string.IsNullOrEmpty(requestedType))
            {
                return Fail(InvalidArgument, "assembly path and type name must be valid UTF-8",
                    error, errorCapacity);
            }
            if (!File.Exists(path))
            {
                return Fail(NotFound, $"script assembly not found: '{path}'", error, errorCapacity);
            }

            int generation = _nextGeneration++;
            string directory = Path.GetDirectoryName(path) ?? ".";
            var context = new ScriptLoadContext($"Whale.Scripting.Script.{generation}", directory);
            try
            {
                Assembly assembly;
                using (var stream = new MemoryStream(File.ReadAllBytes(path), writable: false))
                {
                    // Loading from bytes means the build may replace the DLL
                    // while the old generation is still executing.
                    assembly = context.LoadFromStream(stream);
                }

                string simpleName = requestedType.Split(',')[0].Trim();
                Type? type = assembly.GetType(simpleName, throwOnError: false);
                if (type == null)
                {
                    context.Unload();
                    return Fail(NotFound, $"type '{simpleName}' not found in '{path}'", error, errorCapacity);
                }
                if (!typeof(GameBehaviour).IsAssignableFrom(type) || type.IsAbstract)
                {
                    context.Unload();
                    return Fail(NotFound, $"type '{simpleName}' is not a concrete GameBehaviour",
                        error, errorCapacity);
                }

                var behaviour = (GameBehaviour?)Activator.CreateInstance(type);
                if (behaviour == null)
                {
                    context.Unload();
                    return Fail(ScriptError, $"could not instantiate '{simpleName}'", error, errorCapacity);
                }

                Generations[generation] = new ScriptGeneration(generation, context, assembly, behaviour,
                    Describe(assembly, simpleName));
                *outGeneration = generation;
                _lastError = null;
                return Ok;
            }
            catch (Exception exception)
            {
                context.Unload();
                return Fail(ScriptError, $"failed to load '{path}': {exception.Message}", error,
                    errorCapacity);
            }
        }
        catch (Exception exception)
        {
            return Fail(ScriptError, exception.ToString(), error, errorCapacity);
        }
    }

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static int Create(int generation, uint entity, byte* name, int nameLength, void* transform,
        int transformSize, void* spinner, int spinnerSize, void* playerIntent, int playerIntentSize,
        byte* error, int errorCapacity)
    {
        try
        {
            if (!Generations.TryGetValue(generation, out ScriptGeneration? state))
            {
                return Fail(-4, $"stale script generation {generation}", error, errorCapacity);
            }
            if (transform == null || transformSize < Transform.Size)
            {
                return Fail(InvalidArgument, "Create requires a Transform ABI mirror", error, errorCapacity);
            }

            var nameSpan = nameLength > 0 && name != null
                ? new ReadOnlySpan<byte>(name, nameLength)
                : ReadOnlySpan<byte>.Empty;
            string entityName = Encoding.UTF8.GetString(nameSpan);
            var context = new CreateContext(new Entity(entity), entityName,
                new TransformAccessor(new Span<byte>(transform, transformSize)),
                new SpinnerAccessor(spinner != null && spinnerSize > 0
                    ? new Span<byte>(spinner, spinnerSize)
                    : Span<byte>.Empty),
                new PlayerIntentAccessor(playerIntent != null && playerIntentSize > 0
                    ? new Span<byte>(playerIntent, playerIntentSize)
                    : Span<byte>.Empty),
                generation);

            state.Behaviour.OnCreate(context);
            _lastError = null;
            return Ok;
        }
        catch (Exception exception)
        {
            return Fail(ScriptError, $"OnCreate threw: {exception}", error, errorCapacity);
        }
    }

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static int Update(int generation, uint entity, float deltaTime, void* transform,
        int transformSize, void* spinner, int spinnerSize, void* playerIntent, int playerIntentSize,
        byte* error, int errorCapacity)
    {
        try
        {
            if (!Generations.TryGetValue(generation, out ScriptGeneration? state))
            {
                return Fail(-4, $"stale script generation {generation}", error, errorCapacity);
            }
            if (transform == null || transformSize < Transform.Size)
            {
                return Fail(InvalidArgument, "Update requires a Transform ABI mirror", error, errorCapacity);
            }

            var context = new UpdateContext(new Entity(entity), deltaTime,
                new TransformAccessor(new Span<byte>(transform, transformSize)),
                new SpinnerAccessor(spinner != null && spinnerSize > 0
                    ? new Span<byte>(spinner, spinnerSize)
                    : Span<byte>.Empty),
                new PlayerIntentAccessor(playerIntent != null && playerIntentSize > 0
                    ? new Span<byte>(playerIntent, playerIntentSize)
                    : Span<byte>.Empty),
                generation);

            state.Behaviour.OnUpdate(context);
            _lastError = null;
            return Ok;
        }
        catch (Exception exception)
        {
            return Fail(ScriptError, $"OnUpdate threw: {exception}", error, errorCapacity);
        }
    }

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static int DestroyGeneration(int generation, byte* error, int errorCapacity)
    {
        try
        {
            if (!Generations.Remove(generation, out ScriptGeneration? state))
            {
                return Ok; // Already gone; teardown is idempotent.
            }

            var assembly = new WeakReference(state.Assembly);
            state.Release();
            if (!UnloadAndCollect(state.Context, assembly))
            {
                // Keep the id reserved on the native side instead of reporting a
                // successful unload for a context that is still collectible.
                return Fail(UnloadPending,
                    $"script generation {generation} ALC is still alive after 10 GC attempts",
                    error, errorCapacity);
            }
            _lastError = null;
            return Ok;
        }
        catch (Exception exception)
        {
            return Fail(ScriptError, $"generation unload failed: {exception.Message}", error, errorCapacity);
        }
    }

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static int GenerationInfo(int generation, byte* buffer, int capacity)
    {
        if (!Generations.TryGetValue(generation, out ScriptGeneration? state))
        {
            return 0;
        }
        return CopyUtf8(state.Info, buffer, capacity);
    }

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static int CopyLastError(byte* buffer, int capacity)
    {
        return CopyUtf8(_lastError ?? string.Empty, buffer, capacity);
    }

    // Keeping the unload in a non-inlined frame prevents the JIT from keeping
    // the collectible context alive in the caller's stack when GC.Collect runs.
    // The weak reference tracks the script assembly, which is what actually has
    // to disappear for the old generation to be unloaded.
    [MethodImpl(MethodImplOptions.NoInlining)]
    private static bool UnloadAndCollect(ScriptLoadContext context, WeakReference assembly)
    {
        context.Unload();
        for (int attempt = 0; attempt < 10 && assembly.IsAlive; ++attempt)
        {
            GC.Collect();
            GC.WaitForPendingFinalizers();
            GC.Collect();
        }
        return !assembly.IsAlive;
    }

    private static string Describe(Assembly assembly, string typeName)
    {
        Version? version = assembly.GetName().Version;
        Guid mvid = assembly.ManifestModule.ModuleVersionId;
        return $"{assembly.GetName().Name}, Version={version}, MVID={mvid:n}, Type={typeName}";
    }

    private static int Fail(int status, string message, byte* error, int errorCapacity)
    {
        _lastError = message;
        CopyUtf8(message, error, errorCapacity);
        return status;
    }

    private static int CopyUtf8(string text, byte* buffer, int capacity)
    {
        byte[] bytes = Encoding.UTF8.GetBytes(text);
        if (buffer != null && capacity > 0)
        {
            // Write the whole message when the caller sized the buffer from a
            // previous (NULL, 0) query, which is the native two-pass pattern.
            int write = Math.Min(bytes.Length, capacity);
            if (write > 0)
            {
                bytes.AsSpan(0, write).CopyTo(new Span<byte>(buffer, write));
            }
            if (write < capacity)
            {
                buffer[write] = 0;
            }
        }
        return bytes.Length;
    }

    private sealed class ScriptGeneration
    {
        public ScriptGeneration(int id, ScriptLoadContext context, Assembly assembly,
            GameBehaviour behaviour, string info)
        {
            Id = id;
            Context = context;
            Assembly = assembly;
            Behaviour = behaviour;
            Info = info;
        }

        public int Id { get; }
        public ScriptLoadContext Context { get; }
        public Assembly Assembly { get; private set; }
        public GameBehaviour Behaviour { get; private set; }
        public string Info { get; }

        public void Release()
        {
            Assembly = null!;
            Behaviour = null!;
        }
    }

    /// <summary>
    /// One collectible load context per script generation. Whale.Gameplay is
    /// resolved by the default context so every generation shares the exact
    /// same GameBehaviour type identity; framework assemblies fall back too.
    /// </summary>
    private sealed class ScriptLoadContext : AssemblyLoadContext
    {
        private readonly string _directory;

        public ScriptLoadContext(string name, string directory) : base(name, isCollectible: true)
        {
            _directory = directory;
        }

        protected override Assembly? Load(AssemblyName assemblyName)
        {
            // Share the exact bootstrap assembly (and therefore the exact
            // GameBehaviour type identity) with the context that loaded
            // Whale.Gameplay. Returning null here would ask the default
            // resolver to probe by name, which does not know the bootstrap
            // path.
            if (assemblyName.Name == "Whale.Gameplay")
            {
                return typeof(GameBehaviour).Assembly;
            }
            string? candidate = string.IsNullOrEmpty(assemblyName.Name)
                ? null
                : Path.Combine(_directory, assemblyName.Name + ".dll");
            return candidate != null && File.Exists(candidate)
                ? LoadFromAssemblyPath(candidate)
                : null;
        }
    }
}

[StructLayout(LayoutKind.Sequential)]
public unsafe struct GameplayExports
{
    public uint StructSize;
    public uint AbiVersion;
    public ulong AbiHash;
    public delegate* unmanaged[Cdecl]<byte*, byte*, ulong, ulong, int*, byte*, int, int> LoadGeneration;
    public delegate* unmanaged[Cdecl]<int, uint, byte*, int, void*, int, void*, int, void*, int, byte*, int, int> Create;
    public delegate* unmanaged[Cdecl]<int, uint, float, void*, int, void*, int, void*, int, byte*, int, int> Update;
    public delegate* unmanaged[Cdecl]<int, byte*, int, int> DestroyGeneration;
    public delegate* unmanaged[Cdecl]<int, byte*, int, int> GenerationInfo;
    public delegate* unmanaged[Cdecl]<byte*, int, int> LastError;
}
