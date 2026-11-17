using System;

using Whale.Gameplay;
using Whale.Scripting.Generated;

namespace GameScript;

/// <summary>
/// Sample gameplay behaviour for whale_game. Edit this file, rebuild
/// GameScript.dll, and the running game swaps to the new generation at the next
/// frame boundary; the player entity, physics body, and camera state are kept.
///
/// The behaviour reads the sampled <see cref="PlayerIntentAccessor"/> and writes
/// the intent GameWorld consumes on the next fixed tick. It sprints while the
/// player holds forward; jumping stays under player control (Space).
/// </summary>
public sealed class PlayerBehaviour : GameBehaviour
{
    public override void OnCreate(CreateContext context)
    {
        Console.WriteLine(
            $"[GameScript] OnCreate entity={context.Entity.Value} name={context.Name} generation={context.Generation} intent={(context.PlayerIntent.IsValid ? "yes" : "no")}");
    }

    public override void OnUpdate(UpdateContext context)
    {
        if (!context.PlayerIntent.IsValid)
        {
            return;
        }

        if (context.PlayerIntent.Move.Y > 0.5f)
        {
            context.PlayerIntent.Sprint = true;
        }
    }
}
