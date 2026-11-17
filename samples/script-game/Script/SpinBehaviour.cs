using System;

using Whale.Gameplay;
using Whale.Scripting.Generated;

namespace ScriptGame;

/// <summary>
/// Sample gameplay script. Edit this file, rebuild ScriptGame.dll, and the
/// running whale_script_game process swaps to the new generation at the next
/// frame boundary without touching the scene or entity handle.
/// </summary>
public sealed class SpinBehaviour : GameBehaviour
{
    private float _elapsed;

    public override void OnCreate(CreateContext context)
    {
        context.Spinner.Speed = 1.2f;
        context.Spinner.Enabled = true;
        Console.WriteLine($"[ScriptGame] OnCreate generation={context.Generation} entity={context.Entity.Value} name={context.Name}");
    }

    public override void OnUpdate(UpdateContext context)
    {
        if (!context.Spinner.Enabled)
        {
            return;
        }

        _elapsed += context.DeltaTime;
        context.Transform.RotateY(context.Spinner.Speed * context.DeltaTime);
        // A gentle vertical bob proves the managed side writes the authored
        // transform through the generated accessor, not a shadow copy.
        context.Transform.Position = new Vec3(0.0f, 0.35f * MathF.Sin(_elapsed * 1.7f), 0.0f);
    }
}
