using System;
using System.Runtime.InteropServices;

using Whale.Scripting.Generated;

namespace Whale.Gameplay;

/// <summary>
/// Minimal gameplay contract. A script class derives from this type and is
/// instantiated once per generation; the native runtime calls OnCreate after
/// binding an entity and OnUpdate once per frame.
/// </summary>
public abstract class GameBehaviour
{
    public virtual void OnCreate(CreateContext context)
    {
    }

    public virtual void OnUpdate(UpdateContext context)
    {
    }
}

/// <summary>State passed once when a generation is bound to an entity.</summary>
public ref struct CreateContext
{
    public CreateContext(Entity entity, string name, TransformAccessor transform, SpinnerAccessor spinner,
        PlayerIntentAccessor playerIntent, int generation)
    {
        Entity = entity;
        Name = name;
        Transform = transform;
        Spinner = spinner;
        PlayerIntent = playerIntent;
        Generation = generation;
    }

    public Entity Entity;
    public string Name;
    public TransformAccessor Transform;
    public SpinnerAccessor Spinner;
    public PlayerIntentAccessor PlayerIntent;
    public int Generation;
}

/// <summary>Per-frame state. Spans are valid only for the duration of the call.</summary>
public ref struct UpdateContext
{
    public UpdateContext(Entity entity, float deltaTime, TransformAccessor transform,
        SpinnerAccessor spinner, PlayerIntentAccessor playerIntent, int generation)
    {
        Entity = entity;
        DeltaTime = deltaTime;
        Transform = transform;
        Spinner = spinner;
        PlayerIntent = playerIntent;
        Generation = generation;
    }

    public Entity Entity;
    public float DeltaTime;
    public TransformAccessor Transform;
    public SpinnerAccessor Spinner;
    public PlayerIntentAccessor PlayerIntent;
    public int Generation;
}

/// <summary>
/// Bounds-checked writer over the generated Transform ABI mirror. Every access
/// uses the generated cached Size and Offset_* constants; no reflection runs
/// per frame.
/// </summary>
public readonly ref struct TransformAccessor
{
    private readonly Span<byte> _bytes;

    public TransformAccessor(Span<byte> bytes)
    {
        if (bytes.Length < Transform.Size)
        {
            throw new ArgumentException($"Transform needs {Transform.Size} bytes.", nameof(bytes));
        }
        _bytes = bytes;
    }

    public bool IsValid => _bytes.Length >= Transform.Size;

    public Vec3 Position
    {
        get => MemoryMarshal.Read<Vec3>(_bytes.Slice(Transform.Offset_Position, sizeof(float) * 3));
        set => MemoryMarshal.Write(_bytes.Slice(Transform.Offset_Position, sizeof(float) * 3), in value);
    }

    public Quat Rotation
    {
        get => MemoryMarshal.Read<Quat>(_bytes.Slice(Transform.Offset_Rotation, sizeof(float) * 4));
        set => MemoryMarshal.Write(_bytes.Slice(Transform.Offset_Rotation, sizeof(float) * 4), in value);
    }

    public Vec3 Scale
    {
        get => MemoryMarshal.Read<Vec3>(_bytes.Slice(Transform.Offset_Scale, sizeof(float) * 3));
        set => MemoryMarshal.Write(_bytes.Slice(Transform.Offset_Scale, sizeof(float) * 3), in value);
    }

    /// <summary>Applies a right-multiplied rotation about +Y (radians).</summary>
    public void RotateY(float radians)
    {
        float half = radians * 0.5f;
        Quat delta = new Quat(0.0f, MathF.Sin(half), 0.0f, MathF.Cos(half));
        Rotation = Multiply(delta, Rotation);
    }

    public Transform Read() => Transform.Read(_bytes);

    public void Write(in Transform value) => value.Write(_bytes);

    private static Quat Multiply(in Quat left, in Quat right)
    {
        float x = left.W * right.X + left.X * right.W + left.Y * right.Z - left.Z * right.Y;
        float y = left.W * right.Y - left.X * right.Z + left.Y * right.W + left.Z * right.X;
        float z = left.W * right.Z + left.X * right.Y - left.Y * right.X + left.Z * right.W;
        float w = left.W * right.W - left.X * right.X - left.Y * right.Y - left.Z * right.Z;
        return new Quat(x, y, z, w);
    }
}

/// <summary>
/// Bounds-checked writer over the generated SpinnerComponent mirror. An empty
/// span means the entity has no spinner; IsValid reports that without throwing.
/// </summary>
public readonly ref struct SpinnerAccessor
{
    private readonly Span<byte> _bytes;

    public SpinnerAccessor(Span<byte> bytes)
    {
        _bytes = bytes;
    }

    public bool IsValid => _bytes.Length >= SpinnerComponent.Size;

    public float Speed
    {
        get => IsValid ? MemoryMarshal.Read<float>(_bytes.Slice(SpinnerComponent.Offset_Speed, sizeof(float))) : 0.0f;
        set
        {
            if (IsValid)
            {
                MemoryMarshal.Write(_bytes.Slice(SpinnerComponent.Offset_Speed, sizeof(float)), in value);
            }
        }
    }

    public bool Enabled
    {
        get => IsValid && _bytes[SpinnerComponent.Offset_Enabled] != 0;
        set
        {
            if (IsValid)
            {
                _bytes[SpinnerComponent.Offset_Enabled] = value ? (byte)1 : (byte)0;
            }
        }
    }
}

/// <summary>
/// Bounds-checked writer over the generated PlayerIntent mirror. The native
/// game writes the sampled input into this component before calling OnUpdate
/// and copies the script's result back before the next fixed tick, so a
/// behaviour can read the input and author the intent it wants consumed.
/// An empty span means the entity has no player intent (for example the patrol
/// character); IsValid reports that without throwing.
/// </summary>
public readonly ref struct PlayerIntentAccessor
{
    private readonly Span<byte> _bytes;

    public PlayerIntentAccessor(Span<byte> bytes)
    {
        _bytes = bytes;
    }

    public bool IsValid => _bytes.Length >= PlayerIntent.Size;

    public Vec2 Move
    {
        get => IsValid
            ? MemoryMarshal.Read<Vec2>(_bytes.Slice(PlayerIntent.Offset_Move, sizeof(float) * 2))
            : Vec2.Zero;
        set
        {
            if (IsValid)
            {
                MemoryMarshal.Write(_bytes.Slice(PlayerIntent.Offset_Move, sizeof(float) * 2), in value);
            }
        }
    }

    public bool Sprint
    {
        get => IsValid && _bytes[PlayerIntent.Offset_Sprint] != 0;
        set
        {
            if (IsValid)
            {
                _bytes[PlayerIntent.Offset_Sprint] = value ? (byte)1 : (byte)0;
            }
        }
    }

    public bool Jump
    {
        get => IsValid && _bytes[PlayerIntent.Offset_Jump] != 0;
        set
        {
            if (IsValid)
            {
                _bytes[PlayerIntent.Offset_Jump] = value ? (byte)1 : (byte)0;
            }
        }
    }

    public bool Pause
    {
        get => IsValid && _bytes[PlayerIntent.Offset_Pause] != 0;
        set
        {
            if (IsValid)
            {
                _bytes[PlayerIntent.Offset_Pause] = value ? (byte)1 : (byte)0;
            }
        }
    }

    public PlayerIntent Read() => IsValid ? PlayerIntent.Read(_bytes) : default;

    public void Write(in PlayerIntent value)
    {
        if (IsValid)
        {
            value.Write(_bytes);
        }
    }
}
