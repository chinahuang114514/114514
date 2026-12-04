#pragma once

namespace smartp {

// Presses the game's auto-select key once per command phase so the P-key hooks
// run without the player having to press anything. The keystroke goes through
// the game's normal input path, so the game itself decides when to invoke
// AutoTargetManager.SelectByWinRate/SelectByMaxDmg -- SmartP never mutates game
// state from this thread.
void StartAutoPress() noexcept;
void StopAutoPress() noexcept;

// Called from the P-key hook once the game really reached the command phase.
// The auto-press thread uses it to tell "key accepted" apart from "key swallowed
// while the turn banner / input lock was still up", and retries the press.
void NoteAutoSelectHook() noexcept;

}  // namespace smartp