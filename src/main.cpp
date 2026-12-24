#include <Geode/Geode.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/PauseLayer.hpp>

using namespace geode::prelude;

namespace {

bool isEnabled() {
	return Mod::get()->getSettingValue<bool>("enabled");
}

bool shouldDeferOnDeath() {
	return Mod::get()->getSettingValue<bool>("defer-pause-on-death");
}

bool shouldAutoRecover() {
	return Mod::get()->getSettingValue<bool>("auto-recover-softlock");
}

bool isDebugLog() {
	return Mod::get()->getSettingValue<bool>("debug-log");
}

template <typename... Args>
void debugLog(fmt::format_string<Args...> fmtStr, Args&&... args) {
	if (isDebugLog()) {
		log::info(fmtStr, std::forward<Args>(args)...);
	}
}

PauseLayer* findPauseRecursive(CCNode* node, int depth) {
	if (!node || depth > 8) return nullptr;
	if (auto* p = typeinfo_cast<PauseLayer*>(node)) return p;
	auto* children = node->getChildren();
	if (!children) return nullptr;
	for (unsigned int i = 0; i < children->count(); ++i) {
		if (auto* child = static_cast<CCNode*>(children->objectAtIndex(i))) {
			if (auto* found = findPauseRecursive(child, depth + 1)) return found;
		}
	}
	return nullptr;
}

PauseLayer* findPauseLayerInScene() {
	auto* director = CCDirector::get();
	if (!director) return nullptr;
	auto* scene = director->getRunningScene();
	if (!scene) return nullptr;
	return findPauseRecursive(scene, 0);
}

void ensureDirectorAndTouchesActive() {
	auto* director = CCDirector::get();
	if (!director) return;

	auto* scene = director->getRunningScene();
	if (scene && typeinfo_cast<CCTransitionScene*>(scene)) {
		return;
	}

	if (director->isPaused()) {
		debugLog("[PauseFreezeFix] CCDirector was unexpectedly paused; resuming.");
		director->resume();
	}

	if (auto* td = director->getTouchDispatcher()) {
		if (!td->isDispatchEvents()) {
			debugLog("[PauseFreezeFix] CCTouchDispatcher had dispatchEvents=false; re-enabling.");
			td->setDispatchEvents(true);
		}
	}
}

void ensurePauseLayerResponsive(PauseLayer* pause) {
	if (!pause) return;
	ensureDirectorAndTouchesActive();

	if (!pause->isTouchEnabled()) {
		debugLog("[PauseFreezeFix] PauseLayer had touchEnabled=false; re-enabling.");
		pause->setTouchEnabled(true);
	}
	if (!pause->isKeypadEnabled()) {
		pause->setKeypadEnabled(true);
	}
	if (!pause->m_uiHidden && !pause->isVisible()) {
		debugLog("[PauseFreezeFix] PauseLayer was hidden without m_uiHidden; making visible.");
		pause->setVisible(true);
	}
}

void recoverFromInvisiblePause(PlayLayer* pl) {
	if (!pl) return;
	debugLog("[PauseFreezeFix] Invisible-pause softlock detected (m_isPaused=true with no PauseLayer); recovering.");
	ensureDirectorAndTouchesActive();
	pl->resume();
	if (pl->m_isPaused) {
		pl->m_isPaused = false;
		pl->resumeSchedulerAndActions();
		if (pl->m_uiLayer) {
			pl->m_uiLayer->setTouchEnabled(true);
		}
	}
}

struct ScopedBoolFlag {
	bool& flag;
	explicit ScopedBoolFlag(bool& f) : flag(f) { flag = true; }
	~ScopedBoolFlag() { flag = false; }
};

} // namespace

// All hooked iOS 2.2091 functions verified >= 80 bytes before next iOS symbol:
//   PlayLayer::pauseGame   0x14c3d0 (gap 328B)
//   PlayLayer::resume      0x14c65c (gap 376B)
//   PlayLayer::resetLevel  0x14b4f4 (gap 2984B)
//   PlayLayer::onExit      0x14c844 (gap 80B)
class $modify(PauseFixPlayLayer, PlayLayer) {
	struct Fields {
		bool m_inPauseGame = false;
		bool m_exiting = false;
		bool m_pendingPause = false;
		bool m_pendingPauseUnfocused = false;
	};

	void pauseGame(bool unfocused) {
		if (!isEnabled()) {
			PlayLayer::pauseGame(unfocused);
			return;
		}

		auto* f = m_fields.self();

		// 1. Block re-entrant pauseGame calls
		if (f->m_inPauseGame) {
			debugLog("[PauseFreezeFix] Blocked re-entrant PlayLayer::pauseGame({}).", unfocused);
			return;
		}

		// 2. Block pausing during unsafe lifecycle states (exiting, detached, transition, loading)
		auto* director = CCDirector::get();
		auto* scene = director ? director->getRunningScene() : nullptr;
		if (f->m_exiting || !this->isRunning() || !scene ||
		    typeinfo_cast<CCTransitionScene*>(scene) != nullptr ||
		    this->m_loadingLayer != nullptr) {
			debugLog("[PauseFreezeFix] Blocked pauseGame during unsafe lifecycle state (exiting={}, running={}, loading={}).",
				f->m_exiting, this->isRunning(), this->m_loadingLayer != nullptr);
			return;
		}

		// 3. Check for existing PauseLayer / desynced m_isPaused
		if (auto* existingPause = findPauseLayerInScene()) {
			debugLog("[PauseFreezeFix] PauseLayer already present; skipping duplicate pauseGame.");
			this->m_isPaused = true;
			ensurePauseLayerResponsive(existingPause);
			return;
		}

		if (this->m_isPaused) {
			// m_isPaused was stuck true with no PauseLayer in the scene!
			debugLog("[PauseFreezeFix] Cleared stale m_isPaused=true (no PauseLayer found) before pausing.");
			this->m_isPaused = false;
		}

		// 4. GD 2.209 / 2.2091 death-to-pause freeze fix:
		//    If pausing right after dying while m_inResetDelay is active, defer until resetLevel() completes.
		if (shouldDeferOnDeath() && this->m_inResetDelay) {
			debugLog("[PauseFreezeFix] Deferred pauseGame({}) during death reset delay.", unfocused);
			f->m_pendingPause = true;
			f->m_pendingPauseUnfocused = unfocused;
			return;
		}

		{
			ScopedBoolFlag guard(f->m_inPauseGame);
			PlayLayer::pauseGame(unfocused);
		}

		// 5. Immediate post-pause integrity check
		ensureDirectorAndTouchesActive();
		if (this->m_isPaused) {
			if (auto* pause = findPauseLayerInScene()) {
				ensurePauseLayerResponsive(pause);
			}
			else if (shouldAutoRecover()) {
				recoverFromInvisiblePause(this);
				return;
			}
		}

		// 6. Next-frame integrity check (catches other mods or callbacks removing/hiding PauseLayer on the next tick)
		PlayLayer* rawSelf = this;
		Loader::get()->queueInMainThread([rawSelf]() {
			if (!isEnabled()) return;
			auto* pl = PlayLayer::get();
			if (!pl || pl != rawSelf || !pl->isRunning()) return;
			auto* selfMod = static_cast<PauseFixPlayLayer*>(pl);
			if (selfMod->m_fields->m_exiting) return;

			if (pl->m_isPaused) {
				if (auto* pause = findPauseLayerInScene()) {
					ensurePauseLayerResponsive(pause);
				}
				else if (shouldAutoRecover()) {
					recoverFromInvisiblePause(pl);
				}
			}
		});
	}

	void resume() {
		PlayLayer::resume();
		if (isEnabled()) {
			ensureDirectorAndTouchesActive();
		}
	}

	void resetLevel() {
		auto* f = m_fields.self();

		// If m_isPaused was stuck true with no PauseLayer, clear it before resetting
		if (isEnabled() && shouldAutoRecover() && this->m_isPaused && !findPauseLayerInScene()) {
			debugLog("[PauseFreezeFix] Cleared stuck m_isPaused=true before resetLevel().");
			this->m_isPaused = false;
		}

		PlayLayer::resetLevel();

		if (!isEnabled()) return;

		ensureDirectorAndTouchesActive();

		// If the user pressed pause during the death reset delay, open the pause menu cleanly now
		if (f->m_pendingPause) {
			bool unfocused = f->m_pendingPauseUnfocused;
			f->m_pendingPause = false;
			PlayLayer* rawSelf = this;
			Loader::get()->queueInMainThread([rawSelf, unfocused]() {
				if (!isEnabled()) return;
				auto* pl = PlayLayer::get();
				if (!pl || pl != rawSelf || !pl->isRunning()) return;
				auto* selfMod = static_cast<PauseFixPlayLayer*>(pl);
				if (selfMod->m_fields->m_exiting) return;
				if (!pl->m_isPaused && !pl->m_inResetDelay && !pl->m_hasCompletedLevel) {
					debugLog("[PauseFreezeFix] Executing deferred pauseGame({}) after resetLevel.", unfocused);
					pl->pauseGame(unfocused);
				}
			});
		}
	}

	void onExit() {
		auto* f = m_fields.self();
		f->m_exiting = true;
		f->m_pendingPause = false;
		PlayLayer::onExit();
	}
};

// Verified iOS 2.2091 hook sizes:
//   PauseLayer::customSetup 0x1be0b8 (gap 5464B)
//   PauseLayer::onResume    0x1bf890 (gap 500B)
class $modify(PauseFixPauseLayer, PauseLayer) {
	void customSetup() {
		PauseLayer::customSetup();
		if (isEnabled()) {
			ensurePauseLayerResponsive(this);
		}
	}

	void onResume(CCObject* sender) {
		PauseLayer::onResume(sender);
		if (!isEnabled()) return;

		ensureDirectorAndTouchesActive();

		// Verify PlayLayer actually unpaused if no PauseLayer remains
		Loader::get()->queueInMainThread([]() {
			if (!isEnabled() || !shouldAutoRecover()) return;
			auto* pl = PlayLayer::get();
			if (!pl || !pl->isRunning()) return;
			if (pl->m_isPaused && !findPauseLayerInScene()) {
				recoverFromInvisiblePause(pl);
			}
		});
	}
};
