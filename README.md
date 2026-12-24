# Pause Freeze Fix (iOS)

Prevents Geometry Dash `2.2091` on iOS (Geode `6.1.0`) from randomly freezing or becoming unresponsive when opening the pause menu.

## What It Fixes
- **Death-to-pause race (GD 2.209 / 2.2091 bug):** Defers pauses triggered during `PlayLayer::m_inResetDelay` until `resetLevel()` completes, then opens the pause menu cleanly.
- **Re-entrant / duplicate pause calls:** Blocks nested or duplicate `PlayLayer::pauseGame` calls (e.g. touch + controller + app unfocus firing together) when a `PauseLayer` is already active.
- **Unsafe lifecycle pauses:** Blocks `pauseGame` during `CCTransitionScene`, level loading (`m_loadingLayer`), or `PlayLayer::onExit`.
- **Invisible-pause softlock recovery:** Verifies immediately and on the next frame that a `PauseLayer` actually exists when `m_isPaused == true`; if not, automatically recovers via `PlayLayer::resume()` instead of leaving the game frozen.
- **Touch / director unsticking:** Ensures `CCTouchDispatcher::isDispatchEvents()` is `true`, `CCDirector::isPaused()` is `false`, and `PauseLayer` has touch & keypad input enabled.
