using System;

using Whale.Gameplay;
using Whale.Scripting.Generated;

namespace GameplayScript;

/// <summary>
/// Reload fixture. Variant A rotates at the spinner speed; variant B rotates
/// three times faster and moves the entity to a different height. The test
/// checks both the behaviour swap and that the authored transform survives the
/// swap (rotation keeps accumulating instead of resetting).
/// </summary>
public sealed class SpinBehaviour : GameBehaviour
{
    public override void OnCreate(CreateContext context)
    {
        context.Spinner.Speed = 2.0f;
        context.Spinner.Enabled = true;
        Console.WriteLine($"[GameplayScript] create generation={context.Generation} entity={context.Entity.Value} name={context.Name}");
    }

    public override void OnUpdate(UpdateContext context)
    {
        if (!context.Spinner.Enabled)
        {
            return;
        }

#if SCRIPT_VARIANT_B
        context.Transform.Position = new Vec3(0.0f, 2.0f, 0.0f);
        context.Transform.RotateY(context.Spinner.Speed * context.DeltaTime * 3.0f);
#else
        context.Transform.Position = new Vec3(0.0f, 1.0f, 0.0f);
        context.Transform.RotateY(context.Spinner.Speed * context.DeltaTime);
#endif
    }
}
