#pragma once

#include <nxui/core/Font.hpp>
#include <nxui/core/Input.hpp>
#include <nxui/core/Renderer.hpp>
#include <nxui/core/Texture.hpp>
#include <nxui/Theme.hpp>
#include <nxui/widgets/GlassWidget.hpp>

#include <cstdint>
#include <functional>
#include <string>

extern "C" {
#include "ml_core.h"
#include "ml_pet.h"
#include "ml_review.h"
}

#include "ml_sync.hpp"

namespace switchu::mathlock {

/// Math unlock gate built on top of SwitchU's LockScreen auth gate.
/// Configuration, question bank, pet state and ledger live on the SD card under
/// sdmc:/config/mathlock/ (same files the old sysmodule used).
class MathLockOverlay : public nxui::GlassWidget {
public:
    MathLockOverlay();

    /// True only when sdmc:/config/mathlock/config.ini exists and enabled=1.
    static bool configEnabled();

    void setFonts(nxui::Font* body, nxui::Font* small);
    void setTheme(const nxui::Theme* theme) { m_theme = theme; }
    void setCanvasSize(float w, float h);
    /// resume=true when unlocking back into a suspended game.
    void setOnDone(std::function<void(bool resume)> cb) { m_onDone = std::move(cb); }
    void setOnSfx(std::function<void(bool ok)> cb) { m_onSfx = std::move(cb); }

    /// Opens the gate. Returns false (and stays inactive) when the math lock
    /// should not run: config missing/disabled, wake with lock_on_wake=0, or a
    /// wake inside a session that still has granted play time left.
    bool begin(bool resumeIntent, bool afterWake = false);
    bool isActive() const { return m_active; }

    void handleInput(nxui::Input& input);
    void update(float dt) override;
    void render(nxui::Renderer& ren) override;

private:
    enum class Phase { Answering, Feedback, RoundFailed, Unlocked, ParentPin };

    struct PadGeom {
        float boxX, boxY, boxW, boxH;
        float keyX, keyY, keyW, keyH, gap;
    };

    void startRound();
    void refreshQuestion();
    void submitAnswer(int32_t value);
    void submitParentPin();
    void finish(bool ok);
    void openParentGate();
    void handlePadInput(nxui::Input& input, bool touchLive);
    void handlePadKey(int key); // 0-9, -1 backspace, -2 ok
    int hitPadKey(float x, float y) const;
    int hitChoice(float x, float y) const;
    bool hitParentButton(float x, float y) const;
    bool hitPetPanel(float x, float y) const;
    void advanceAfterFeedback();
    PadGeom padGeom(bool fullCanvas) const;

    // Pet companion + ledger + rewards
    void initRoundSession();
    void savePet();
    void feedPet();
    void switchPet(int delta);
    void showToast(const std::string& msg, float seconds = 1.6f);
    void appendLedger(const char* event, int delta, const MlQuestion& q, const char* extra);
    int currentPetSpecies() const;
    const char* petSpeciesCn(int index) const;
    void ensurePetTexture(nxui::Renderer& ren);
    void drawPetSprite(nxui::Renderer& ren, float cx, float cy, float size, float alpha = 1.f);
    float petMood01() const;

    void drawBackdrop(nxui::Renderer& ren);
    void drawHeader(nxui::Renderer& ren, const char* title, const std::string& right);
    void drawQuestion(nxui::Renderer& ren);
    void drawChoices(nxui::Renderer& ren);
    void drawNumberPad(nxui::Renderer& ren, const std::string& value, bool masked, bool fullCanvas);
    void drawPetPanel(nxui::Renderer& ren);
    void drawFeedback(nxui::Renderer& ren);
    void drawToast(nxui::Renderer& ren, const std::string& msg);
    void drawRoundFailed(nxui::Renderer& ren);
    void drawUnlocked(nxui::Renderer& ren);
    void drawParent(nxui::Renderer& ren);

    nxui::Font* m_font = nullptr;
    nxui::Font* m_smallFont = nullptr;
    const nxui::Theme* m_theme = nullptr;
    std::function<void(bool)> m_onDone;
    std::function<void(bool)> m_onSfx;

    bool m_active = false;
    bool m_resume = false;
    bool m_parentUnlocked = false; // passed via parent PIN -> no auto-lock budget
    Phase m_phase = Phase::Answering;
    MlConfig m_cfg{};
    MlRuntime m_rt{};
    MlReviewBook m_book{};
    MlQuestion m_q{};

    int m_correct = 0;
    int m_wrong = 0;
    int m_answered = 0;
    int m_roundCorrect = 0;
    int m_roundStars = 0;
    bool m_pendingUnlock = false;
    bool m_pendingRoundFailed = false;

    // Runtime feature switches read from sdmc:/config/mathlock/features.ini
    // (pet=0 / sync=0). Default on; lets a build be bisected on the console
    // without recompiling if a new component misbehaves at boot.
    bool m_featPet = true;
    bool m_featSync = true;
    bool m_traceFirstRender = false;
    void loadFeatures();

    // Companion pet (stars bank / feeding / collection)
    MlPet m_pet{};
    uint32_t m_eventSeq = 0;
    float m_petAnim = 0.f;
    float m_feedPulse = 0.f;
    nxui::Texture m_petTex;
    int m_petTexSpecies = -1;
    bool m_petTexFailed = false;

    std::string m_input; // typed digits (number answer or parent PIN)
    int m_padFocus = 11;    // 0-8 digits 1..9, 9 backspace, 10 zero, 11 ok
    int m_choiceFocus = 0;  // 0..3

    bool m_waitRelease = true;
    bool m_suppressOpenTouch = true;
    float m_phaseTimer = 0.f;
    float m_feedbackLeft = 0.f;
    bool m_feedbackCorrect = false;
    std::string m_feedbackText;
    std::string m_toast;
    float m_toastLeft = 0.f;
    float m_shake = 0.f;
    float m_canvasW = 1280.f;
    float m_canvasH = 720.f;
};

} // namespace switchu::mathlock
