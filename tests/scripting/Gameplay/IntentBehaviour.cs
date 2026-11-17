using Whale.Gameplay;
using Whale.Scripting.Generated;

namespace GameplayScript;

/// <summary>
/// Exercises the PlayerIntent mirror added by V2: it reads the sampled move
/// vector and writes a different intent, proving both directions of the
/// generated component bridge without touching the rest of the reload fixture.
/// </summary>
public sealed class IntentBehaviour : GameBehaviour
{
    public override void OnUpdate(UpdateContext context)
    {
        if (!context.PlayerIntent.IsValid)
        {
            return;
        }

        Vec2 move = context.PlayerIntent.Move;
        context.PlayerIntent.Move = new Vec2(move.X + 0.5f, 3.0f);
        context.PlayerIntent.Sprint = true;
        context.PlayerIntent.Jump = true;
    }
}
