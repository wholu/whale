namespace Smoke;

/// <summary>
/// A type only touched from the collectible load-context smoke test. Keeping it
/// in this assembly means loading Smoke.dll into a second context also loads a
/// concrete type that must disappear when that context is unloaded.
/// </summary>
public sealed class CollectibleProbe
{
    public int Value { get; } = 7;

    public int Bump() => Value + 1;
}
