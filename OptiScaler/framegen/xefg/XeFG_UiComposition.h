#pragma once

namespace xefg
{
// When XeFG's UI composition is switched on and off: on at the first HUD-less picture, then it stays on until the
// setting (or another rule in XeFG_Dx12::UiCompositionWanted) switches it off. Each toggle costs a 10-frame pause.
// It does not go off when HUD-less stops: XeFG's AUTO UI mode picks per frame from tagged inputs, and a frame with
// neither a HUD-less nor a UI texture is generated identically to composition off. Dropping composition on missed
// HUD-less frames caused ~1 Hz cutouts in games that tag their own HUD-less with HUDFix off (e.g. Phantom Blade Zero),
// because no HUD-less is captured while paused so every resume looked like a stop.
class UiCompositionPolicy
{
  public:
    enum class Action
    {
        None,
        Enable,
        Disable
    };

    // Called once per dispatched frame.
    // `wanted`: config asks for UI composition and nothing rules it out.
    // `hudless`: the frame being dispatched has a HUD-less resource tagged.
    Action Frame(bool wanted, bool hudless)
    {
        if (!wanted)
            return Set(false);

        return hudless ? Set(true) : Action::None;
    }

    // Called when frame generation resumes after a pause: free moment to disable composition if no longer wanted,
    // avoiding a second 10-frame pause later.
    Action Resume(bool wanted) { return wanted ? Action::None : Set(false); }

    // A new XeFG swapchain context starts with UI composition disabled.
    void Reset() { _applied = false; }

    bool Applied() const { return _applied; }

  private:
    Action Set(bool on)
    {
        if (on == _applied)
            return Action::None;

        _applied = on;
        return on ? Action::Enable : Action::Disable;
    }

    bool _applied = false;
};
} // namespace xefg
