using System;

using Whale.Gameplay;
using Whale.Scripting.Generated;

namespace GameScript;

/// <summary>
/// Game-side reload fixture. Variant A forces sprint whenever the player holds
/// forward; variant B ignores input and walks forward by itself. Both read and
/// write the PlayerIntent mirror, so the test covers intent marshalling plus
/// the frame-boundary generation swap.
/// </summary>
public sealed class PlayerBehaviour : GameBehaviour
{
    public override void OnCreate(CreateContext context)
    {
        Console.WriteLine(
            $"[GameScript] create generation={context.Generation} entity={context.Entity.Value} name={context.Name} intent={(context.PlayerIntent.IsValid ? "yes" : "no")}");
    }

    public override void OnUpdate(UpdateContext context)
    {
        if (!context.PlayerIntent.IsValid)
        {
            return;
        }

#if SCRIPT_VARIANT_B
        context.PlayerIntent.Move = new Vec2(0.0f, 1.0f);
        context.PlayerIntent.Sprint = false;
#else
        if (context.PlayerIntent.Move.Y > 0.0f)
        {
            context.PlayerIntent.Sprint = true;
        }
#endif
    }
}
