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
    enum class Phase {
        Answering,
        Feedback,
        RoundFailed,
        Unlocked,
        ParentPin,      // enter existing parent PIN
        ParentSetup,    // set / change parent PIN (two entries)
        ParentMenu,     // parent settings list
        Dex,            // companion collection (图鉴)
        ReviewList,     // mistake book list
        ReviewQuiz,     // retry one mistake
        ReviewFeedback  // feedback between review questions
    };

    struct PadGeom {
        float boxX, boxY, boxW, boxH;
        float keyX, keyY, keyW, keyH, gap;
    };

    void startRound();
    void refreshQuestion();
    void submitAnswer(int32_t value);
    void submitParentPin();
    void submitPinEntry();
    void finish(bool ok);
    void openParentGate();
    void saveConfig();
    void handlePadInput(nxui::Input& input, bool touchLive);
    void handlePadKey(int key); // 0-9, -1 backspace, -2 ok
    int hitPadKey(float x, float y) const;
    int hitChoice(float x, float y) const;
    bool hitParentButton(float x, float y) const;
    bool hitPetPanel(float x, float y) const;
    bool isParentPad() const { return m_phase == Phase::ParentPin || m_phase == Phase::ParentSetup; }
    void advanceAfterFeedback();
    PadGeom padGeom(bool fullCanvas) const;

    // Parent settings menu
    void openParentMenu();
    void adjustParentMenu(int dir);
    void activateParentMenuRow();
    void handleParentMenuInput(nxui::Input& input, bool touchLive);
    const char* parentRowLabel(int row) const;
    std::string parentRowValue(int row) const;

    // Companion collection (图鉴)
    void openDex();
    void handleDexInput(nxui::Input& input, bool touchLive);
    void drawDex(nxui::Renderer& ren);

    // Mistake book + retry
    void openReviewList();
    void startReviewQuiz();
    void loadReviewQuestion();
    void submitReviewAnswer(int32_t value);
    void advanceReviewFeedback();
    void handleReviewListInput(nxui::Input& input, bool touchLive);
    void handleReviewQuizInput(nxui::Input& input, bool touchLive);
    void drawReviewList(nxui::Renderer& ren);
    void drawReviewQuiz(nxui::Renderer& ren);

    // Pet companion + ledger + rewards
    void initRoundSession();
    void savePet();
    void feedPet();
    void switchPet(int delta);
    void showToast(const std::string& msg, float seconds = 1.6f);
    void appendLedger(const char* event, int delta, const MlQuestion& q, const char* extra);
    int currentPetSpecies() const;
    const char* petSpeciesCn(int index) const;
    void ensurePetTexture(nxui::Renderer& ren, int species);
    void drawPetSprite(nxui::Renderer& ren, float cx, float cy, float size, float alpha = 1.f,
                       int species = -1);
    float petMood01() const;
    void drawProgressBar(nxui::Renderer& ren, float x, float y, float w, float h,
                         float pct, const nxui::Color& fill);

    void drawBackdrop(nxui::Renderer& ren);
    void drawHeader(nxui::Renderer& ren, const char* title, const std::string& right);
    void drawQuestionFor(nxui::Renderer& ren, const MlQuestion& q, bool showParentBtn);
    void drawChoicesFor(nxui::Renderer& ren, const MlQuestion& q, int focus, bool active);
    void drawQuestion(nxui::Renderer& ren);
    void drawChoices(nxui::Renderer& ren);
    void drawNumberPad(nxui::Renderer& ren, const std::string& value, bool masked, bool fullCanvas);
    void drawPetPanel(nxui::Renderer& ren);
    void drawFeedback(nxui::Renderer& ren);
    void drawToast(nxui::Renderer& ren, const std::string& msg);
    void drawRoundFailed(nxui::Renderer& ren);
    void drawUnlocked(nxui::Renderer& ren);
    void drawParent(nxui::Renderer& ren);
    void drawParentSetup(nxui::Renderer& ren);
    void drawParentMenu(nxui::Renderer& ren);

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
    bool m_qIsReview = false;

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

    // Parent PIN setup / settings menu state
    int m_pinStage = 0;        // 0 = enter new PIN, 1 = repeat to confirm
    bool m_pinChange = false;  // true = came from settings menu, false = first-time setup
    std::string m_pinFirst;
    int m_menuSel = 0;

    // Dex state
    int m_dexIndex = 0;
    // Review state
    int m_listSel = 0;
    int m_reviewIdx = 0;
    MlQuestion m_reviewQ{};
    bool m_reviewFbOk = false;
    std::string m_reviewFbText;
    float m_reviewFbLeft = 0.f;

    std::string m_input; // typed digits (number answer or PIN)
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
