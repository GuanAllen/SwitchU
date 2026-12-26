#include "MathLockOverlay.hpp"

#include "core/DebugLog.hpp"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

namespace switchu::mathlock {
namespace {

constexpr const char* kConfigPath = "sdmc:/config/mathlock/config.ini";
constexpr const char* kReviewPath = "sdmc:/config/mathlock/review.ini";
constexpr const char* kPetPath    = "sdmc:/config/mathlock/pet.ini";
constexpr const char* kFeaturesPath = "sdmc:/config/mathlock/features.ini";
constexpr const char* kTracePath  = "sdmc:/config/mathlock/boot_trace.log";
constexpr const char* kLedgerPath = "sdmc:/config/mathlock/ledger.jsonl";
constexpr const char* kNotePath   = "sdmc:/config/mathlock/ota_note.txt";
// Play budget handoff to the daemon: written on every mathlock pass, polled by
// the sysmodule which suspends the running title once the granted minutes are
// used up. Parent-PIN unlock removes it (no auto-lock for that session).
constexpr const char* kPlayBudgetPath = "sdmc:/config/mathlock/playtime.ini";
// Remaining seconds of the current grant, mirrored by the daemon (on grant,
// every ~10 s of play, and right before sleep). Wake inside a paid session
// reads it to skip another quiz round.
constexpr const char* kBudgetLeftPath = "sdmc:/config/mathlock/budget_left.ini";
constexpr const char* kBankDir    = "sdmc:/config/mathlock/";

// Answering screen geometry (1280x720 reference): question card on top, the
// answering widgets on the left, the companion pet panel on the right.
constexpr float kQuestionY = 70.f;
constexpr float kQuestionH = 150.f;
constexpr float kAreaX = 48.f;
constexpr float kAreaW = 944.f;
constexpr float kPanelX = 1012.f;
constexpr float kPanelY = 244.f;
constexpr float kPanelW = 220.f;
constexpr float kPanelH = 350.f;
constexpr float kFeedbackY = 636.f;

// Parent settings menu geometry (1280x720 reference).
constexpr float kMenuX = 150.f;
constexpr float kMenuY0 = 118.f;
constexpr float kMenuRowH = 38.f;
constexpr float kMenuW = 980.f;

enum ParentRow {
    PR_UNLOCK = 0,
    PR_PIN,
    PR_QUESTIONS,
    PR_MIN_CORRECT,
    PR_PLAY_MIN,
    PR_BONUS,
    PR_WAKE_LOCK,
    PR_SUBJ_MATH,
    PR_SUBJ_CHINESE,
    PR_SUBJ_ENGLISH,
    PR_SUBJ_SCIENCE,
    PR_PET_ALL,
    PR_CLEAR_PIN,
    PR_BACK,
    PR_COUNT
};

const nxui::Color kBgTop(0.055f, 0.085f, 0.155f, 0.97f);
const nxui::Color kBgBottom(0.02f, 0.03f, 0.055f, 0.97f);
const nxui::Color kCard(0.095f, 0.12f, 0.17f, 0.97f);
const nxui::Color kCardEdge(1.f, 1.f, 1.f, 0.10f);
const nxui::Color kText(0.97f, 0.98f, 1.f, 1.f);
const nxui::Color kMuted(0.72f, 0.77f, 0.84f, 0.92f);
const nxui::Color kKey(0.14f, 0.175f, 0.24f, 1.f);
const nxui::Color kKeyFocus(0.27f, 0.47f, 0.78f, 1.f);
const nxui::Color kGood(0.36f, 0.82f, 0.55f, 1.f);
const nxui::Color kGoodBg(0.09f, 0.28f, 0.17f, 0.94f);
const nxui::Color kWarn(0.98f, 0.66f, 0.32f, 1.f);
const nxui::Color kWarnBg(0.32f, 0.19f, 0.08f, 0.94f);
const nxui::Color kStar(1.f, 0.82f, 0.28f, 1.f);

const char* kPadLabels[12] = {
    "1", "2", "3", "4", "5", "6", "7", "8", "9", "<-", "0", "确定"
};

const char* const kPetCnNames[ML_PET_SPRITE_COUNT] = {
    "皮丘", "伊布", "妙蛙种子", "皮卡丘", "小火龙", "杰尼龟", "胖丁", "喵喵",
    "可达鸭", "卡比兽", "梦幻", "妙蛙草", "火恐龙", "卡咪龟", "雷丘", "水伊布",
    "雷伊布", "火伊布", "妙蛙花", "喷火龙", "水箭龟", "超梦"
};

/// Hands the granted play minutes to the daemon. seq increments on every pass
/// so the sysmodule can tell a fresh grant from the one it already consumed.
void writePlayBudget(uint16_t minutes) {
    uint32_t seq = 0;
    if (FILE* f = std::fopen(kPlayBudgetPath, "rb")) {
        char buf[96] = {0};
        if (std::fgets(buf, sizeof(buf), f)) {
            const char* p = std::strstr(buf, "seq=");
            if (p) seq = static_cast<uint32_t>(std::strtoul(p + 4, nullptr, 10));
        }
        std::fclose(f);
    }
    ++seq;
    char body[64];
    std::snprintf(body, sizeof(body), "seq=%u\nminutes=%u\n",
                  static_cast<unsigned>(seq), static_cast<unsigned>(minutes));
    const std::string tmp = std::string(kPlayBudgetPath) + ".tmp";
    FILE* f = std::fopen(tmp.c_str(), "wb");
    if (f) {
        std::fputs(body, f);
        std::fclose(f);
        std::remove(kPlayBudgetPath);
        if (std::rename(tmp.c_str(), kPlayBudgetPath) == 0) return;
        std::remove(tmp.c_str());
    }
    // sdmc fallback: direct rewrite so the grant is never silently skipped.
    if (FILE* d = std::fopen(kPlayBudgetPath, "wb")) {
        std::fputs(body, d);
        std::fclose(d);
    }
}

void clearPlayBudget() {
    std::remove(kPlayBudgetPath);
}

/// Unused granted play seconds published by the daemon (0 when unknown).
uint32_t readBudgetLeftSec() {
    FILE* f = std::fopen(kBudgetLeftPath, "rb");
    if (!f) return 0;
    char buf[96] = {0};
    const size_t n = std::fread(buf, 1, sizeof(buf) - 1, f);
    std::fclose(f);
    buf[n] = '\0';
    const char* p = std::strstr(buf, "remaining_sec=");
    if (!p) return 0;
    return static_cast<uint32_t>(std::strtoul(p + 14, nullptr, 10));
}

/// Unbuffered append trace on the SD card: written with fflush+close on every
/// call so a hard crash still leaves the last reached milestone on disk.
void bootTrace(const char* fmt, ...) {
    FILE* f = std::fopen(kTracePath, "a");
    if (!f) return;
    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(f, fmt, ap);
    va_end(ap);
    std::fputc('\n', f);
    std::fflush(f);
    std::fclose(f);
}

uint64_t nowNs() {
    struct timespec ts {};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * ML_NS_PER_SEC +
           static_cast<uint64_t>(ts.tv_nsec);
}

bool navPressed(nxui::Input& input, nxui::Button dpad, nxui::Button lStick,
                nxui::Button rStick) {
    return input.isDown(dpad) || input.isDown(lStick) || input.isDown(rStick);
}

std::string answerText(const MlQuestion& q) {
    if (q.answer_type == ML_ANSWER_CHOICE && q.answer >= 1 && q.answer <= 4)
        return std::string(1, static_cast<char>('A' + q.answer - 1));
    char buf[24];
    std::snprintf(buf, sizeof(buf), "%d", static_cast<int>(q.answer));
    return std::string(buf);
}

/// Greedy UTF-8 line wrap based on nxui::Font::measure().
std::vector<std::string> wrapLines(nxui::Font* f, const std::string& text,
                                   float maxWidth, float scale) {
    std::vector<std::string> out;
    if (!f || text.empty()) {
        out.push_back(text);
        return out;
    }
    std::string line;
    size_t i = 0;
    while (i < text.size()) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        size_t len = c < 0x80 ? 1 : (c < 0xE0 ? 2 : (c < 0xF0 ? 3 : 4));
        if (i + len > text.size()) len = 1;
        const std::string ch = text.substr(i, len);
        i += len;
        if (ch == "\n") {
            out.push_back(line);
            line.clear();
            continue;
        }
        if (ch == "\r") continue;
        if (line.empty() && ch == " ") continue;
        const std::string cand = line + ch;
        if (!line.empty() && f->measure(cand).x * scale > maxWidth) {
            out.push_back(line);
            line = ch == " " ? std::string() : ch;
        } else {
            line = cand;
        }
    }
    if (!line.empty() || out.empty()) out.push_back(line);
    return out;
}

void drawTextCentered(nxui::Renderer& ren, nxui::Font* f, const std::string& s,
                      float cx, float cy, const nxui::Color& col, float scale = 1.f) {
    if (!f || s.empty()) return;
    const auto m = f->measure(s);
    f->draw(ren, s, {cx - m.x * scale * 0.5f, cy - m.y * scale * 0.5f}, col, scale);
}

/// JSON string sanitizer matching the old sysmodule ledger writer.
void jsonClean(const char* in, char* out, size_t cap) {
    size_t j = 0;
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(in ? in : "");
         *p && j + 2 < cap; ++p) {
        if (*p == '"' || *p == '\\' || *p < 0x20) { out[j++] = ' '; continue; }
        out[j++] = static_cast<char>(*p);
    }
    out[j] = '\0';
}

} // namespace

MathLockOverlay::MathLockOverlay() {
    setVisible(false);
    setFocusable(true);
    setLiquidGlassEnabled(false);
    setForceLiquidGlass(false);
    setBlurEnabled(false);
    setFrameworkTouchEnabled(false);
    // Swallow FocusManager actions; real input handling lives in handleInput().
    auto swallow = []() {};
    for (auto b : {nxui::Button::A, nxui::Button::B, nxui::Button::X, nxui::Button::Y,
                   nxui::Button::Plus, nxui::Button::Minus,
                   nxui::Button::DUp, nxui::Button::DDown,
                   nxui::Button::DLeft, nxui::Button::DRight,
                   nxui::Button::LStickU, nxui::Button::LStickD,
                   nxui::Button::LStickL, nxui::Button::LStickR,
                   nxui::Button::RStickU, nxui::Button::RStickD,
                   nxui::Button::RStickL, nxui::Button::RStickR,
                   nxui::Button::L, nxui::Button::R,
                   nxui::Button::ZL, nxui::Button::ZR}) {
        addAction(static_cast<std::uint64_t>(b), swallow);
    }
}

bool MathLockOverlay::configEnabled() {
    MlConfig cfg;
    if (ml_config_load(&cfg, kConfigPath) != 0) return false;
    return cfg.enabled != 0;
}

void MathLockOverlay::setFonts(nxui::Font* body, nxui::Font* small) {
    m_font = body;
    m_smallFont = small;
}

void MathLockOverlay::setCanvasSize(float w, float h) {
    m_canvasW = w > 1.f ? w : 1280.f;
    m_canvasH = h > 1.f ? h : 720.f;
    setRect({0.f, 0.f, m_canvasW, m_canvasH});
}

void MathLockOverlay::loadFeatures() {
    m_featPet = true;
    m_featSync = true;
    FILE* f = std::fopen(kFeaturesPath, "rb");
    if (!f) return;
    char buf[512];
    const size_t n = std::fread(buf, 1, sizeof(buf) - 1, f);
    std::fclose(f);
    buf[n] = '\0';
    auto off = [&](const char* key) -> bool {
        const char* p = std::strstr(buf, key);
        if (!p) return false;
        p += std::strlen(key);
        while (*p == ' ' || *p == '\t') ++p;
        if (*p != '=') return false;
        ++p;
        while (*p == ' ' || *p == '\t') ++p;
        return *p == '0' || *p == 'f' || *p == 'F' || *p == 'n' || *p == 'N';
    };
    if (off("pet")) m_featPet = false;
    if (off("sync")) m_featSync = false;
}

bool MathLockOverlay::begin(bool resumeIntent, bool afterWake) {
    // Already on screen: never restart the round (would reset the question,
    // focus and pending input). The gate can be re-entered whenever the Lock
    // screen underneath fires its own unlock action.
    if (m_active) return true;
    loadFeatures();
    m_traceFirstRender = false;
    m_parentUnlocked = false;
    bootTrace("begin enter resume=%d wake=%d pet=%d sync=%d", resumeIntent ? 1 : 0,
              afterWake ? 1 : 0, m_featPet ? 1 : 0, m_featSync ? 1 : 0);
    if (ml_config_load(&m_cfg, kConfigPath) != 0) return false;
    bootTrace("config loaded enabled=%d q=%u min=%u", m_cfg.enabled ? 1 : 0,
              static_cast<unsigned>(m_cfg.questions_per_unlock),
              static_cast<unsigned>(m_cfg.min_correct_to_play));
    if (!m_cfg.enabled) return false;
    if (resumeIntent && !m_cfg.lock_on_wake) return false;
    // Wake inside a session whose granted play time is not used up yet: let
    // the user back in without another round. A cold boot (afterWake=0, no
    // restart intent) still quizzes even if leftover time exists on disk.
    if (resumeIntent || afterWake) {
        const uint32_t left = readBudgetLeftSec();
        if (left > 0) {
            bootTrace("gate skipped: play budget left %u s resume=%d wake=%d",
                      static_cast<unsigned>(left), resumeIntent ? 1 : 0,
                      afterWake ? 1 : 0);
            DebugLog::log("[mathlock] skip quiz: play budget left %u s resume=%d wake=%d",
                          static_cast<unsigned>(left), resumeIntent ? 1 : 0,
                          afterWake ? 1 : 0);
            return false;
        }
    }

    m_resume = resumeIntent;
    ml_review_init(&m_book);
    ml_review_load(&m_book, kReviewPath);
    {
        // Legacy review entries have no answer type/options; recover them from
        // the bank so choice mistakes never come back with the number pad.
        const int rvFixed = ml_review_resolve_bank(&m_book, kBankDir);
        if (rvFixed > 0) {
            ml_review_save(&m_book, kReviewPath);
            bootTrace("review resolved from bank=%d total=%u", rvFixed,
                      static_cast<unsigned>(m_book.count));
        }
    }
    m_rt = MlRuntime{};
    ml_runtime_reset(&m_rt, &m_cfg, nowNs());
    bootTrace("review+runtime ready");

    initRoundSession();
    bootTrace("round session ready");

    m_toast.clear();
    m_toastLeft = 0.f;
    m_shake = 0.f;
    m_qIsReview = false;
    m_dexIndex = currentPetSpecies();
    m_listSel = 0;
    m_reviewIdx = 0;
    m_reviewFbLeft = 0.f;
    m_menuSel = 0;
    // One-shot note left by the background OTA downloader ("reboot to apply").
    if (FILE* nf = std::fopen(kNotePath, "rb")) {
        char note[128] = {0};
        if (std::fgets(note, sizeof(note), nf)) {
            size_t n = std::strlen(note);
            while (n && (note[n - 1] == '\n' || note[n - 1] == '\r')) note[--n] = '\0';
            if (note[0]) {
                m_toast = note;
                m_toastLeft = 6.f;
            }
        }
        std::fclose(nf);
        std::remove(kNotePath);
    }
    startRound();
    bootTrace("round started qid=%u subject=%u type=%u", static_cast<unsigned>(m_q.qid),
              static_cast<unsigned>(m_q.subject), static_cast<unsigned>(m_q.answer_type));

    m_active = true;
    setVisible(true);
    m_waitRelease = true;
    m_suppressOpenTouch = true;
    bootTrace("begin done active=1");
    DebugLog::log("[mathlock] gate open resume=%d grade=%u Q=%u min=%u subject_mask=0x%02x "
                  "pet=%d stars=%u unlocked=%u",
                  resumeIntent ? 1 : 0, static_cast<unsigned>(m_cfg.grade),
                  static_cast<unsigned>(m_cfg.questions_per_unlock),
                  static_cast<unsigned>(m_cfg.min_correct_to_play),
                  static_cast<unsigned>(m_cfg.subject_mask),
                  currentPetSpecies(), static_cast<unsigned>(m_pet.stars_bank),
                  static_cast<unsigned>(m_pet.unlocked_count));
    return true;
}

/* ---------------- Pet companion / ledger session ---------------- */

void MathLockOverlay::initRoundSession() {
    const uint32_t nowSec = static_cast<uint32_t>(std::time(nullptr));
    if (m_featPet) {
        bootTrace("pet: load start");
        bool hadPetFile = false;
        if (FILE* pf = std::fopen(kPetPath, "rb")) {
            hadPetFile = true;
            std::fclose(pf);
        }
        ml_pet_load(&m_pet, kPetPath);
        bool dirty = !hadPetFile;
        if (m_pet.last_feed_ts == 0 || m_pet.last_feed_ts > nowSec + 86400u) {
            // First run (or a wall clock that jumped backwards): start the slow
            // hunger decay from now instead of letting it floor at 20.
            m_pet.last_feed_ts = nowSec;
            dirty = true;
        }
        if (!hadPetFile && m_cfg.pet_species < m_pet.unlocked_count) {
            m_pet.selected = m_cfg.pet_species;
        }
        if (m_cfg.pet_unlock_all && m_pet.unlocked_count < ML_PET_SPRITE_COUNT) {
            ml_pet_set_unlock_all(&m_pet, 1);
            dirty = true;
        }
        if (m_pet.selected >= m_pet.unlocked_count) m_pet.selected = 0;
        bootTrace("pet: loaded dirty=%d unlocked=%u bank=%u", dirty ? 1 : 0,
                  static_cast<unsigned>(m_pet.unlocked_count),
                  static_cast<unsigned>(m_pet.stars_bank));
        if (dirty) savePet();
        bootTrace("pet: save done");
    }

    // Recover the highest event_id already in ledger.jsonl so ids stay unique
    // across reboots (NAS ingest is idempotent on (device_id, event_id)).
    m_eventSeq = 0;
    if (FILE* f = std::fopen(kLedgerPath, "rb")) {
        char line[2048];
        while (std::fgets(line, sizeof(line), f)) {
            const char* p = std::strstr(line, "\"event_id\":");
            if (!p) continue;
            unsigned long id = std::strtoul(p + 11, nullptr, 10);
            if (id > m_eventSeq && id <= 0xFFFFFFFFUL) m_eventSeq = static_cast<uint32_t>(id);
        }
        std::fclose(f);
    }
}

void MathLockOverlay::savePet() {
    if (ml_pet_save(&m_pet, kPetPath) != 0)
        DebugLog::log("[mathlock] pet.ini save failed");
}

int MathLockOverlay::currentPetSpecies() const {
    int s = static_cast<int>(m_pet.selected);
    if (s < 0) s = 0;
    const int cap = std::min<int>(static_cast<int>(m_pet.unlocked_count), ML_PET_SPRITE_COUNT);
    if (cap > 0 && s >= cap) s = cap - 1;
    if (s >= ML_PET_SPRITE_COUNT) s = ML_PET_SPRITE_COUNT - 1;
    return s;
}

const char* MathLockOverlay::petSpeciesCn(int index) const {
    if (index < 0 || index >= ML_PET_SPRITE_COUNT) return "伙伴";
    return kPetCnNames[index];
}

float MathLockOverlay::petMood01() const {
    const uint32_t nowSec = static_cast<uint32_t>(std::time(nullptr));
    return static_cast<float>(ml_pet_mood_now(&m_pet, nowSec)) / 100.f;
}

void MathLockOverlay::feedPet() {
    if (!m_featPet) return;
    const uint32_t nowSec = static_cast<uint32_t>(std::time(nullptr));
    const int r = ml_pet_feed(&m_pet, nowSec);
    bootTrace("feed r=%d bank=%u", r, static_cast<unsigned>(m_pet.stars_bank));
    if (r < 0) {
        showToast("星星不够，答对题目就能攒星星", 1.8f);
        if (m_onSfx) m_onSfx(false);
        return;
    }
    savePet();
    m_feedPulse = 1.f;
    if (r > 0 && r < ML_PET_SPRITE_COUNT) {
        char msg[96];
        std::snprintf(msg, sizeof(msg), "解锁新伙伴：%s！", petSpeciesCn(r));
        showToast(msg, 2.4f);
    } else {
        showToast("吃得真开心！", 1.3f);
    }
    if (m_onSfx) m_onSfx(true);
    DebugLog::log("[mathlock] pet fed: bank=%u feeds=%u unlocked=%u selected=%d",
                  static_cast<unsigned>(m_pet.stars_bank),
                  static_cast<unsigned>(m_pet.total_feeds),
                  static_cast<unsigned>(m_pet.unlocked_count), currentPetSpecies());
}

void MathLockOverlay::switchPet(int delta) {
    if (!m_featPet) return;
    const int prev = currentPetSpecies();
    const int next = ml_pet_select(&m_pet, delta);
    bootTrace("pet select prev=%d next=%d delta=%d cnt=%u", prev, next, delta,
              static_cast<unsigned>(m_pet.unlocked_count));
    if (next < 0 || next == prev) return;
    savePet();
    char msg[64];
    std::snprintf(msg, sizeof(msg), "伙伴：%s", petSpeciesCn(next));
    showToast(msg, 1.0f);
}

void MathLockOverlay::showToast(const std::string& msg, float seconds) {
    m_toast = msg;
    m_toastLeft = seconds;
}

void MathLockOverlay::appendLedger(const char* event, int delta, const MlQuestion& q,
                                   const char* extra) {
    FILE* f = std::fopen(kLedgerPath, "a");
    if (!f) return;
    char safeExtra[ML_PROMPT_MAX];
    jsonClean(extra, safeExtra, sizeof(safeExtra));
    char answer[ML_OPT_MAX];
    if (q.answer_type == ML_ANSWER_CHOICE && q.answer >= 1 && q.answer <= 4) {
        jsonClean(q.options[q.answer - 1], answer, sizeof(answer));
    } else {
        char num[24];
        std::snprintf(num, sizeof(num), "%d", static_cast<int>(q.answer));
        jsonClean(num, answer, sizeof(answer));
    }
    ++m_eventSeq;
    std::fprintf(f,
        "{\"event_id\":%u,\"ts\":%llu,\"event\":\"%s\",\"delta\":%d,"
        "\"stars\":%u,\"today_stars\":%u,\"total_stars\":%u,\"seq\":%u,"
        "\"correct\":%u,\"wrong\":%u,\"grade\":%u,"
        "\"subject\":%u,\"qid\":%u,\"answer\":\"%s\",\"extra\":\"%s\"}\n",
        m_eventSeq, static_cast<unsigned long long>(std::time(nullptr)), event, delta,
        static_cast<unsigned>(m_rt.total_stars), static_cast<unsigned>(m_rt.today_stars),
        static_cast<unsigned>(m_rt.total_stars), static_cast<unsigned>(m_rt.seq),
        static_cast<unsigned>(m_rt.correct), static_cast<unsigned>(m_rt.wrong),
        static_cast<unsigned>(m_cfg.grade),
        static_cast<unsigned>(q.subject), static_cast<unsigned>(q.qid),
        answer, safeExtra);
    std::fclose(f);
}

/* ---------------- Round flow ---------------- */

void MathLockOverlay::startRound() {
    const uint64_t now = nowNs();
    ml_challenge_begin(&m_rt, &m_cfg, now);
    // Up to 3 wrong-answer review items open the round (round-robin). They are
    // counted as normal questions; answering one right frees it from the book.
    m_rt.review_slot_count = 0;
    if (m_book.count > 0) {
        MlQuestion rv[ML_REVIEW_PER_ROUND];
        const uint8_t rn = ml_review_take(&m_book, ML_REVIEW_PER_ROUND, rv, m_cfg.grade);
        for (uint8_t i = 0; i < rn; i++) m_rt.review_slots[i] = rv[i];
        m_rt.review_slot_count = rn;
        ml_review_save(&m_book, kReviewPath);
        bootTrace("review slots=%u total=%u", static_cast<unsigned>(rn),
                  static_cast<unsigned>(m_book.count));
    }
    m_correct = 0;
    m_wrong = 0;
    m_answered = 0;
    m_roundCorrect = 0;
    m_roundStars = 0;
    m_pendingUnlock = false;
    m_pendingRoundFailed = false;
    m_phase = Phase::Answering;
    m_phaseTimer = 0.f;
    m_feedbackLeft = 0.f;
    m_feedbackCorrect = false;
    m_feedbackText.clear();
    refreshQuestion();
}

void MathLockOverlay::refreshQuestion() {
    m_qIsReview = m_rt.review_slot_count > 0 &&
                  (m_rt.correct + m_rt.wrong) < m_rt.review_slot_count;
    ml_question_for_app(&m_q, &m_cfg, &m_rt, kBankDir);
    m_input.clear();
    m_padFocus = 11;
    m_choiceFocus = 0;
}

void MathLockOverlay::finish(bool ok) {
    if (!m_active) return;
    m_active = false;
    setVisible(false);
    m_input.clear();
    if (!ok) return;
    const bool resume = m_resume;
    if (m_parentUnlocked) {
        // Parent PIN bypass: no auto-lock budget for this session.
        clearPlayBudget();
        bootTrace("budget: cleared (parent unlock)");
    } else {
        const uint16_t base = ml_play_minutes_for_correct(
            &m_cfg, static_cast<uint32_t>(m_correct));
        const uint32_t penalty = static_cast<uint32_t>(m_wrong) * m_cfg.wrong_penalty_minutes;
        const uint16_t granted = base > penalty ? static_cast<uint16_t>(base - penalty) : 1;
        writePlayBudget(granted);
        bootTrace("budget: granted %u min", static_cast<unsigned>(granted));
    }
    DebugLog::log("[mathlock] gate passed resume=%d", resume ? 1 : 0);
    bootTrace("gate passed resume=%d sync=%d", resume ? 1 : 0, m_featSync ? 1 : 0);
    // Idempotent fallback: the sync worker is normally started when the menu
    // boots (WiiUMenuApp), independent of the lock gate. Keeping this call
    // lets a features.ini edit that enables sync mid-session start it after
    // the next unlock. The lock screen itself never depends on the network.
    if (m_featSync) syncEnsureStarted();
    if (m_onSfx) m_onSfx(true);
    auto cb = m_onDone;
    if (cb) cb(resume);
}

void MathLockOverlay::openParentGate() {
    m_phaseTimer = 0.f;
    m_input.clear();
    m_padFocus = 11;
    m_toast.clear();
    m_toastLeft = 0.f;
    if (m_cfg.passcode_hash == 0) {
        // First use: ask the parent to pick a PIN instead of refusing.
        m_phase = Phase::ParentSetup;
        m_pinStage = 0;
        m_pinChange = false;
        m_pinFirst.clear();
        return;
    }
    m_phase = Phase::ParentPin;
}

void MathLockOverlay::submitParentPin() {
    if (m_input.empty()) {
        showToast("请先输入家长密码", 1.2f);
        return;
    }
    const uint32_t h = ml_config_hash_passcode(m_input.c_str());
    if (m_cfg.passcode_hash != 0 && h == m_cfg.passcode_hash) {
        bootTrace("parent pin ok -> settings");
        openParentMenu();
        return;
    }
    showToast("家长密码不正确", 1.4f);
    m_shake = 1.f;
    m_input.clear();
    if (m_onSfx) m_onSfx(false);
}

void MathLockOverlay::saveConfig() {
    if (ml_config_save(&m_cfg, kConfigPath) != 0)
        DebugLog::log("[mathlock] config save failed");
}

void MathLockOverlay::submitPinEntry() {
    if (m_input.size() < 4) {
        showToast("密码至少 4 位数字", 1.5f);
        m_shake = 1.f;
        return;
    }
    if (m_pinStage == 0) {
        m_pinFirst = m_input;
        m_input.clear();
        m_pinStage = 1;
        showToast("请再输入一次确认", 1.4f);
        return;
    }
    if (m_input != m_pinFirst) {
        showToast("两次输入不一致，请重新设置", 1.8f);
        m_shake = 1.f;
        m_pinStage = 0;
        m_pinFirst.clear();
        m_input.clear();
        if (m_onSfx) m_onSfx(false);
        return;
    }
    m_cfg.passcode_hash = ml_config_hash_passcode(m_input.c_str());
    saveConfig();
    bootTrace("pin saved len=%u change=%d", static_cast<unsigned>(m_input.size()),
              m_pinChange ? 1 : 0);
    m_input.clear();
    m_padFocus = 11;
    m_pinFirst.clear();
    m_pinStage = 0;
    if (m_onSfx) m_onSfx(true);
    if (m_pinChange) {
        m_phase = Phase::ParentMenu;
        showToast("家长密码已修改", 1.6f);
    } else {
        m_phase = Phase::Answering;
        showToast("家长密码已设置，下次可从「家长」进入设置", 2.4f);
    }
}

/* ---------------- Parent settings ---------------- */

void MathLockOverlay::openParentMenu() {
    m_phase = Phase::ParentMenu;
    m_menuSel = 0;
    m_phaseTimer = 0.f;
    m_input.clear();
    m_padFocus = 11;
    m_toast.clear();
    m_toastLeft = 0.f;
    bootTrace("parent menu open");
}

const char* MathLockOverlay::parentRowLabel(int row) const {
    switch (row) {
    case PR_UNLOCK:        return "家长解锁（跳过答题，本次不自动锁定）";
    case PR_PIN:           return "修改家长密码";
    case PR_QUESTIONS:     return "每轮答题数";
    case PR_MIN_CORRECT:   return "至少答对题数";
    case PR_PLAY_MIN:      return "基础游戏时长";
    case PR_BONUS:         return "每多答对一题奖励";
    case PR_WAKE_LOCK:     return "休眠唤醒后重新答题";
    case PR_SUBJ_MATH:     return "包含数学";
    case PR_SUBJ_CHINESE:  return "包含语文";
    case PR_SUBJ_ENGLISH:  return "包含英语";
    case PR_SUBJ_SCIENCE:  return "包含百科";
    case PR_PET_ALL:       return "喂食解锁全部伙伴";
    case PR_CLEAR_PIN:     return "清除家长密码";
    case PR_BACK:          return "返回";
    default:               return "";
    }
}

std::string MathLockOverlay::parentRowValue(int row) const {
    char buf[64];
    switch (row) {
    case PR_UNLOCK:      return "按 A 解锁";
    case PR_PIN:         return "按 A 修改";
    case PR_QUESTIONS:
        std::snprintf(buf, sizeof(buf), "%u 题", static_cast<unsigned>(m_cfg.questions_per_unlock));
        return buf;
    case PR_MIN_CORRECT:
        std::snprintf(buf, sizeof(buf), "%u 题", static_cast<unsigned>(m_cfg.min_correct_to_play));
        return buf;
    case PR_PLAY_MIN:
        std::snprintf(buf, sizeof(buf), "%u 分钟", static_cast<unsigned>(m_cfg.play_minutes));
        return buf;
    case PR_BONUS:
        std::snprintf(buf, sizeof(buf), "%u 分钟", static_cast<unsigned>(m_cfg.bonus_minutes_per_correct));
        return buf;
    case PR_WAKE_LOCK:   return m_cfg.lock_on_wake ? "开" : "关";
    case PR_SUBJ_MATH:   return (m_cfg.subject_mask & 1u) ? "开" : "关";
    case PR_SUBJ_CHINESE:return (m_cfg.subject_mask & 2u) ? "开" : "关";
    case PR_SUBJ_ENGLISH:return (m_cfg.subject_mask & 4u) ? "开" : "关";
    case PR_SUBJ_SCIENCE:return (m_cfg.subject_mask & 8u) ? "开" : "关";
    case PR_PET_ALL:     return m_cfg.pet_unlock_all ? "开" : "关";
    case PR_CLEAR_PIN:   return "按 A 清除";
    case PR_BACK:        return "";
    default:             return "";
    }
}

void MathLockOverlay::adjustParentMenu(int dir) {
    if (dir == 0) return;
    bool changed = true;
    switch (m_menuSel) {
    case PR_QUESTIONS: {
        int v = static_cast<int>(m_cfg.questions_per_unlock) + dir;
        v = std::clamp(v, 1, 10);
        m_cfg.questions_per_unlock = static_cast<uint8_t>(v);
        if (m_cfg.min_correct_to_play > m_cfg.questions_per_unlock)
            m_cfg.min_correct_to_play = m_cfg.questions_per_unlock;
        break;
    }
    case PR_MIN_CORRECT: {
        int v = static_cast<int>(m_cfg.min_correct_to_play) + dir;
        v = std::clamp(v, 1, static_cast<int>(m_cfg.questions_per_unlock));
        m_cfg.min_correct_to_play = static_cast<uint8_t>(v);
        break;
    }
    case PR_PLAY_MIN: {
        int v = static_cast<int>(m_cfg.play_minutes) + dir * 5;
        v = std::clamp(v, 5, 120);
        m_cfg.play_minutes = static_cast<uint16_t>(v);
        break;
    }
    case PR_BONUS: {
        int v = static_cast<int>(m_cfg.bonus_minutes_per_correct) + dir;
        v = std::clamp(v, 0, 10);
        m_cfg.bonus_minutes_per_correct = static_cast<uint8_t>(v);
        break;
    }
    case PR_WAKE_LOCK:
        m_cfg.lock_on_wake = m_cfg.lock_on_wake ? 0 : 1;
        break;
    case PR_SUBJ_MATH:
    case PR_SUBJ_CHINESE:
    case PR_SUBJ_ENGLISH:
    case PR_SUBJ_SCIENCE: {
        const uint8_t bit = static_cast<uint8_t>(1u << (m_menuSel - PR_SUBJ_MATH));
        const uint8_t mask = static_cast<uint8_t>(m_cfg.subject_mask ^ bit);
        if (mask == 0) {
            showToast("至少要保留一个科目", 1.5f);
            changed = false;
            break;
        }
        m_cfg.subject_mask = mask;
        break;
    }
    case PR_PET_ALL: {
        const int enabled = m_cfg.pet_unlock_all ? 0 : 1;
        if (m_featPet) {
            ml_pet_set_unlock_all(&m_pet, enabled);
            if (m_pet.selected >= m_pet.unlocked_count)
                m_pet.selected = static_cast<uint8_t>(m_pet.unlocked_count - 1);
            savePet();
            m_dexIndex = currentPetSpecies();
        }
        m_cfg.pet_unlock_all = static_cast<uint8_t>(enabled);
        showToast(enabled ? "已解锁全部伙伴" : "已恢复按喂食解锁", 1.6f);
        break;
    }
    default:
        changed = false;
        break;
    }
    if (changed) {
        saveConfig();
        bootTrace("cfg q=%u min=%u play=%u bonus=%u wake=%u mask=0x%x petall=%d",
                  static_cast<unsigned>(m_cfg.questions_per_unlock),
                  static_cast<unsigned>(m_cfg.min_correct_to_play),
                  static_cast<unsigned>(m_cfg.play_minutes),
                  static_cast<unsigned>(m_cfg.bonus_minutes_per_correct),
                  static_cast<unsigned>(m_cfg.lock_on_wake),
                  static_cast<unsigned>(m_cfg.subject_mask),
                  m_cfg.pet_unlock_all ? 1 : 0);
        if (m_onSfx) m_onSfx(true);
    }
}

void MathLockOverlay::activateParentMenuRow() {
    switch (m_menuSel) {
    case PR_UNLOCK:
        m_parentUnlocked = true;
        finish(true);
        return;
    case PR_PIN:
        m_pinChange = true;
        m_pinStage = 0;
        m_pinFirst.clear();
        m_input.clear();
        m_padFocus = 11;
        m_phase = Phase::ParentSetup;
        showToast("请输入新的家长密码（4~6 位）", 2.0f);
        return;
    case PR_CLEAR_PIN:
        m_cfg.passcode_hash = 0;
        saveConfig();
        bootTrace("pin cleared");
        showToast("家长密码已清除", 1.8f);
        return;
    case PR_BACK:
        m_phase = Phase::Answering;
        m_toast.clear();
        m_toastLeft = 0.f;
        return;
    default:
        adjustParentMenu(1);
        return;
    }
}

void MathLockOverlay::handleParentMenuInput(nxui::Input& input, bool touchLive) {
    using B = nxui::Button;
    if (input.isDown(B::B) || input.isDown(B::Minus)) {
        m_phase = Phase::Answering;
        m_toast.clear();
        m_toastLeft = 0.f;
        return;
    }
    if (navPressed(input, B::DUp, B::LStickU, B::RStickU))
        m_menuSel = (m_menuSel + PR_COUNT - 1) % PR_COUNT;
    if (navPressed(input, B::DDown, B::LStickD, B::RStickD))
        m_menuSel = (m_menuSel + 1) % PR_COUNT;
    if (navPressed(input, B::DLeft, B::LStickL, B::RStickL))
        adjustParentMenu(-1);
    if (navPressed(input, B::DRight, B::LStickR, B::RStickR))
        adjustParentMenu(1);
    if (input.isDown(B::A) || input.isDown(B::Plus))
        activateParentMenuRow();
    if (touchLive && input.touchDown()) {
        const float ty = input.touchY();
        if (ty >= kMenuY0 && ty < kMenuY0 + PR_COUNT * kMenuRowH) {
            const int row = static_cast<int>((ty - kMenuY0) / kMenuRowH);
            const float tx = input.touchX();
            if (row >= 0 && row < PR_COUNT) {
                m_menuSel = row;
                if (tx < m_canvasW * 0.25f) adjustParentMenu(-1);
                else if (tx > m_canvasW * 0.75f) adjustParentMenu(1);
                else activateParentMenuRow();
            }
        }
    }
}

/* ---------------- Companion dex (图鉴) ---------------- */

void MathLockOverlay::openDex() {
    m_dexIndex = currentPetSpecies();
    m_phase = Phase::Dex;
    m_waitRelease = true;
    m_toast.clear();
    m_toastLeft = 0.f;
    bootTrace("dex open at=%d unlocked=%u", m_dexIndex, static_cast<unsigned>(m_pet.unlocked_count));
}

void MathLockOverlay::handleDexInput(nxui::Input& input, bool touchLive) {
    using B = nxui::Button;
    if (input.isDown(B::B) || input.isDown(B::Minus)) {
        m_phase = Phase::Answering;
        return;
    }
    if (navPressed(input, B::DLeft, B::LStickL, B::RStickL) || input.isDown(B::L))
        m_dexIndex = (m_dexIndex + ML_PET_SPRITE_COUNT - 1) % ML_PET_SPRITE_COUNT;
    if (navPressed(input, B::DRight, B::LStickR, B::RStickR) || input.isDown(B::R))
        m_dexIndex = (m_dexIndex + 1) % ML_PET_SPRITE_COUNT;

    auto trySelect = [this]() {
        if (m_dexIndex < m_pet.unlocked_count) {
            m_pet.selected = static_cast<uint8_t>(m_dexIndex);
            savePet();
            showToast(std::string("已设为伙伴：") + petSpeciesCn(m_dexIndex), 1.6f);
            bootTrace("dex select=%d", m_dexIndex);
        } else {
            const int need = std::max(0,
                (m_dexIndex - 2) * static_cast<int>(ML_PET_FEEDS_PER_UNLOCK) -
                static_cast<int>(m_pet.total_feeds));
            char msg[96];
            std::snprintf(msg, sizeof(msg), "还没解锁，再喂食 %d 次就能认识它", need);
            showToast(msg, 2.0f);
        }
    };

    if (input.isDown(B::A) || input.isDown(B::Plus)) {
        trySelect();
        return;
    }
    if (touchLive && input.touchDown()) {
        const float tx = input.touchX();
        const float ty = input.touchY();
        if (ty >= m_canvasH - 100.f) {
            if (tx < m_canvasW / 3.f)
                m_dexIndex = (m_dexIndex + ML_PET_SPRITE_COUNT - 1) % ML_PET_SPRITE_COUNT;
            else if (tx > m_canvasW * 2.f / 3.f)
                m_dexIndex = (m_dexIndex + 1) % ML_PET_SPRITE_COUNT;
            else
                m_phase = Phase::Answering;
        } else if (ty >= 96.f && ty <= 566.f) {
            trySelect();
        }
    }
}

/* ---------------- Mistake book (错题本) ---------------- */

void MathLockOverlay::openReviewList() {
    if (m_book.count == 0) {
        showToast("错题本是空的，真棒！", 1.8f);
        return;
    }
    m_listSel = m_book.cursor < m_book.count ? m_book.cursor : 0;
    m_phase = Phase::ReviewList;
    m_waitRelease = true;
    m_toast.clear();
    m_toastLeft = 0.f;
    bootTrace("review list open count=%u", static_cast<unsigned>(m_book.count));
}

void MathLockOverlay::loadReviewQuestion() {
    if (m_book.count == 0) return;
    if (m_reviewIdx < 0) m_reviewIdx = 0;
    if (m_reviewIdx >= m_book.count) m_reviewIdx = m_book.count - 1;
    const MlReviewItem& it = m_book.items[m_reviewIdx];
    std::memset(&m_reviewQ, 0, sizeof(m_reviewQ));
    std::snprintf(m_reviewQ.prompt, sizeof(m_reviewQ.prompt), "%s", it.prompt);
    m_reviewQ.answer = it.answer;
    m_reviewQ.answer_type = it.answer_type;
    m_reviewQ.subject = it.subject;
    m_reviewQ.kind = 9;
    for (int k = 0; k < 4; k++)
        std::snprintf(m_reviewQ.options[k], sizeof(m_reviewQ.options[k]), "%s", it.options[k]);
    m_input.clear();
    m_padFocus = 11;
    m_choiceFocus = 0;
    m_phaseTimer = 0.f;
}

void MathLockOverlay::startReviewQuiz() {
    if (m_book.count == 0) {
        m_phase = Phase::Answering;
        return;
    }
    if (m_listSel >= m_book.count) m_listSel = m_book.count - 1;
    m_reviewIdx = m_listSel;
    loadReviewQuestion();
    m_phase = Phase::ReviewQuiz;
    m_waitRelease = true;
    m_toast.clear();
    m_toastLeft = 0.f;
    bootTrace("review quiz start idx=%d count=%u", m_reviewIdx,
              static_cast<unsigned>(m_book.count));
}

void MathLockOverlay::submitReviewAnswer(int32_t value) {
    if (m_phase != Phase::ReviewQuiz) return;
    const bool ok = ml_answer_check(&m_reviewQ, value) != 0;
    m_reviewFbOk = ok;
    m_reviewFbLeft = ok ? 1.0f : 1.9f;
    m_phaseTimer = 0.f;
    if (ok) {
        if (ml_review_master(&m_book, &m_reviewQ) > 0) ml_review_save(&m_book, kReviewPath);
        m_reviewFbText = "答对了！这道错题已经掌握";
        if (m_onSfx) m_onSfx(true);
        if (m_featPet) {
            ml_pet_add_exp(&m_pet, 1);
            savePet();
        }
    } else {
        ml_review_add(&m_book, &m_reviewQ);
        ml_review_save(&m_book, kReviewPath);
        m_reviewFbText = std::string("正确答案是 ") + answerText(m_reviewQ);
        m_shake = 1.f;
        if (m_onSfx) m_onSfx(false);
    }
    m_input.clear();
    m_phase = Phase::ReviewFeedback;
    bootTrace("review submit value=%d ok=%d left=%u", static_cast<int>(value), ok ? 1 : 0,
              static_cast<unsigned>(m_book.count));
}

void MathLockOverlay::advanceReviewFeedback() {
    m_reviewFbLeft = 0.f;
    if (m_book.count == 0) {
        m_phase = Phase::Answering;
        showToast("错题全部掌握啦，真棒！", 2.2f);
        bootTrace("review quiz complete");
        return;
    }
    if (m_reviewFbOk) m_reviewIdx = m_reviewIdx % m_book.count;
    else m_reviewIdx = (m_reviewIdx + 1) % m_book.count;
    loadReviewQuestion();
    m_phase = Phase::ReviewQuiz;
    m_waitRelease = true;
}

void MathLockOverlay::handleReviewListInput(nxui::Input& input, bool touchLive) {
    using B = nxui::Button;
    if (input.isDown(B::B) || input.isDown(B::Minus)) {
        m_phase = Phase::Answering;
        return;
    }
    if (m_book.count == 0) {
        m_phase = Phase::Answering;
        return;
    }
    if (navPressed(input, B::DUp, B::LStickU, B::RStickU))
        m_listSel = (m_listSel + m_book.count - 1) % m_book.count;
    if (navPressed(input, B::DDown, B::LStickD, B::RStickD))
        m_listSel = (m_listSel + 1) % m_book.count;
    if (input.isDown(B::A) || input.isDown(B::Plus)) {
        startReviewQuiz();
        return;
    }
    if (touchLive && input.touchDown()) {
        const float tx = input.touchX();
        const float ty = input.touchY();
        if (ty >= m_canvasH - 100.f) {
            if (tx < m_canvasW * 0.5f) startReviewQuiz();
            else m_phase = Phase::Answering;
        } else if (ty >= 118.f && ty < 118.f + 6 * 84.f) {
            const int row = static_cast<int>((ty - 118.f) / 84.f);
            const int base = (m_listSel / 6) * 6;
            const int idx = base + row;
            if (row >= 0 && row < 6 && idx < static_cast<int>(m_book.count)) m_listSel = idx;
        }
    }
}

void MathLockOverlay::handleReviewQuizInput(nxui::Input& input, bool touchLive) {
    using B = nxui::Button;
    if (input.isDown(B::B)) {
        // Leave retry mode (progress on mastered items is already saved).
        m_phase = Phase::Answering;
        m_input.clear();
        return;
    }
    if (m_reviewQ.answer_type == ML_ANSWER_CHOICE) {
        if (touchLive && input.touchDown()) {
            const int hit = hitChoice(input.touchX(), input.touchY());
            if (hit >= 0) {
                m_choiceFocus = hit;
                submitReviewAnswer(hit + 1);
            }
            return;
        }
        if (navPressed(input, B::DLeft, B::LStickL, B::RStickL) ||
            navPressed(input, B::DRight, B::LStickR, B::RStickR))
            m_choiceFocus ^= 1;
        if (navPressed(input, B::DUp, B::LStickU, B::RStickU) ||
            navPressed(input, B::DDown, B::LStickD, B::RStickD))
            m_choiceFocus ^= 2;
        if (input.isDown(B::A)) submitReviewAnswer(m_choiceFocus + 1);
        return;
    }
    if (touchLive && input.touchDown()) {
        const int hit = hitPadKey(input.touchX(), input.touchY());
        if (hit >= 0) {
            m_padFocus = hit;
            handlePadKey(hit < 9 ? hit + 1 : (hit == 9 ? -1 : (hit == 10 ? 0 : -2)));
            return;
        }
    }
    if (navPressed(input, B::DLeft, B::LStickL, B::RStickL))
        m_padFocus = (m_padFocus % 3 == 0) ? m_padFocus + 2 : m_padFocus - 1;
    if (navPressed(input, B::DRight, B::LStickR, B::RStickR))
        m_padFocus = (m_padFocus % 3 == 2) ? m_padFocus - 2 : m_padFocus + 1;
    if (navPressed(input, B::DUp, B::LStickU, B::RStickU))
        m_padFocus = (m_padFocus < 3) ? m_padFocus + 9 : m_padFocus - 3;
    if (navPressed(input, B::DDown, B::LStickD, B::RStickD))
        m_padFocus = (m_padFocus >= 9) ? m_padFocus - 9 : m_padFocus + 3;
    m_padFocus = std::clamp(m_padFocus, 0, 11);
    if (input.isDown(B::A)) {
        const int hit = m_padFocus;
        handlePadKey(hit < 9 ? hit + 1 : (hit == 9 ? -1 : (hit == 10 ? 0 : -2)));
    }
    if (input.isDown(B::Y)) handlePadKey(-1);
}

void MathLockOverlay::submitAnswer(int32_t value) {
    if (m_phase != Phase::Answering) return;
    const uint64_t now = nowNs();
    const uint32_t totalBefore = m_rt.total_stars;
    int unlocked = 0;
    const int res = ml_answer_submit_bank(&m_rt, &m_cfg, value, now, &unlocked, kBankDir);
    bootTrace("submit value=%d res=%d unlocked=%d", static_cast<int>(value), res, unlocked);
    if (res < 0) return;
    std::snprintf(m_rt.last_prompt, sizeof(m_rt.last_prompt), "%s", m_q.prompt);

    if (res == 1) {
        const uint32_t gained = m_rt.total_stars - totalBefore;
        m_correct++;
        m_roundStars += static_cast<int>(gained);
        m_feedbackCorrect = true;
        if (m_featPet) {
            ml_pet_add_exp(&m_pet, 1);
            if (gained > 0) ml_pet_add_stars(&m_pet, gained);
            savePet();
        }
        if (gained > 0) {
            m_feedbackText = "答对了！+1 颗星";
            // Same rule as the old sysmodule: a "correct" ledger event is
            // emitted only when stars were actually awarded (daily cap).
            appendLedger("correct", 1, m_q, m_q.prompt);
        } else {
            m_feedbackText = "答对了！";
        }
        if (m_qIsReview) {
            if (ml_review_master(&m_book, &m_q) > 0) ml_review_save(&m_book, kReviewPath);
            m_feedbackText += " 错题已掌握";
            bootTrace("review mastered left=%u", static_cast<unsigned>(m_book.count));
        }
        if (m_onSfx) m_onSfx(true);
    } else {
        m_wrong++;
        m_feedbackCorrect = false;
        m_feedbackText = std::string("答错了，正确答案是 ") + answerText(m_q);
        if (m_onSfx) m_onSfx(false);
        m_shake = 1.f;
        if (ml_review_add(&m_book, &m_q) >= 0)
            ml_review_save(&m_book, kReviewPath);
        appendLedger("wrong", 0, m_q, m_q.prompt);
    }
    m_answered++;
    m_phase = Phase::Feedback;
    m_phaseTimer = 0.f;
    m_feedbackLeft = res == 1 ? 0.95f : 1.9f;
    m_pendingUnlock = unlocked != 0;
    if (m_pendingUnlock) {
        const uint16_t mins = ml_play_minutes_for_correct(&m_cfg, m_rt.correct);
        appendLedger("unlock", static_cast<int>(mins), m_q, "playtime granted");
    }
    m_pendingRoundFailed = !m_pendingUnlock && m_answered >= static_cast<int>(m_cfg.questions_per_unlock);
    m_input.clear();
}

void MathLockOverlay::advanceAfterFeedback() {
    if (m_pendingUnlock) {
        m_phase = Phase::Unlocked;
        m_phaseTimer = 0.f;
        return;
    }
    if (m_pendingRoundFailed) {
        m_roundCorrect = m_correct;
        m_phase = Phase::RoundFailed;
        m_phaseTimer = 0.f;
        DebugLog::log("[mathlock] round failed correct=%d need=%u",
                      m_correct, static_cast<unsigned>(m_cfg.min_correct_to_play));
        return;
    }
    refreshQuestion();
    m_phase = Phase::Answering;
    m_phaseTimer = 0.f;
}

/* ---------------- Geometry + input ---------------- */

MathLockOverlay::PadGeom MathLockOverlay::padGeom(bool fullCanvas) const {
    PadGeom g{};
    g.boxW = 520.f;
    g.boxH = 60.f;
    g.boxY = 238.f;
    g.keyW = 148.f;
    g.keyH = 60.f;
    g.gap = 10.f;
    g.keyY = 312.f;
    const float totalW = 3.f * g.keyW + 2.f * g.gap;
    if (fullCanvas) {
        g.boxX = (m_canvasW - g.boxW) * 0.5f;
        g.keyX = (m_canvasW - totalW) * 0.5f;
    } else {
        g.boxX = kAreaX + (kAreaW - g.boxW) * 0.5f;
        g.keyX = kAreaX + (kAreaW - totalW) * 0.5f;
    }
    return g;
}

void MathLockOverlay::handlePadKey(int key) {
    if (m_phase == Phase::ParentPin || m_phase == Phase::ParentSetup) {
        if (key >= 0) {
            if (m_input.size() < 8) m_input.push_back(static_cast<char>('0' + key));
        } else if (key == -1) {
            if (!m_input.empty()) m_input.pop_back();
        } else if (key == -2) {
            if (m_phase == Phase::ParentSetup) submitPinEntry();
            else submitParentPin();
        }
        return;
    }
    if (m_phase == Phase::ReviewQuiz) {
        if (key >= 0) {
            if (m_input.size() < 6) m_input.push_back(static_cast<char>('0' + key));
        } else if (key == -1) {
            if (!m_input.empty()) m_input.pop_back();
        } else if (key == -2) {
            if (m_input.empty()) {
                showToast("请先输入答案", 1.2f);
                return;
            }
            submitReviewAnswer(std::atoi(m_input.c_str()));
        }
        return;
    }
    if (m_phase != Phase::Answering) return;
    if (key >= 0) {
        if (m_input.size() < 6) m_input.push_back(static_cast<char>('0' + key));
    } else if (key == -1) {
        if (!m_input.empty()) m_input.pop_back();
    } else if (key == -2) {
        if (m_input.empty()) {
            showToast("请先输入答案", 1.2f);
            return;
        }
        submitAnswer(std::atoi(m_input.c_str()));
    }
}

int MathLockOverlay::hitPadKey(float x, float y) const {
    const PadGeom g = padGeom(isParentPad());
    for (int i = 0; i < 12; i++) {
        const float rx = g.keyX + (i % 3) * (g.keyW + g.gap);
        const float ry = g.keyY + (i / 3) * (g.keyH + g.gap);
        if (x >= rx && x <= rx + g.keyW && y >= ry && y <= ry + g.keyH)
            return i;
    }
    return -1;
}

int MathLockOverlay::hitChoice(float x, float y) const {
    const float x0 = kAreaX, y0 = 250.f;
    const float w = (kAreaW - 16.f) * 0.5f;
    const float h = 150.f, gapY = 16.f;
    for (int i = 0; i < 4; i++) {
        const float rx = x0 + (i % 2) * (w + 16.f);
        const float ry = y0 + (i / 2) * (h + gapY);
        if (x >= rx && x <= rx + w && y >= ry && y <= ry + h)
            return i;
    }
    return -1;
}

bool MathLockOverlay::hitParentButton(float x, float y) const {
    return x >= m_canvasW - 176.f && x <= m_canvasW - 56.f && y >= 18.f && y <= 60.f;
}

bool MathLockOverlay::hitPetPanel(float x, float y) const {
    if (!m_featPet) return false;
    return x >= kPanelX && x <= kPanelX + kPanelW && y >= kPanelY && y <= kPanelY + kPanelH;
}

void MathLockOverlay::handlePadInput(nxui::Input& input, bool touchLive) {
    using B = nxui::Button;
    auto press = [this](int hit) {
        m_padFocus = hit;
        handlePadKey(hit < 9 ? hit + 1 : (hit == 9 ? -1 : (hit == 10 ? 0 : -2)));
    };

    if (touchLive && input.touchDown()) {
        const int hit = hitPadKey(input.touchX(), input.touchY());
        if (hit >= 0) {
            press(hit);
            return;
        }
    }
    if (navPressed(input, B::DLeft, B::LStickL, B::RStickL))
        m_padFocus = (m_padFocus % 3 == 0) ? m_padFocus + 2 : m_padFocus - 1;
    if (navPressed(input, B::DRight, B::LStickR, B::RStickR))
        m_padFocus = (m_padFocus % 3 == 2) ? m_padFocus - 2 : m_padFocus + 1;
    if (navPressed(input, B::DUp, B::LStickU, B::RStickU))
        m_padFocus = (m_padFocus < 3) ? m_padFocus + 9 : m_padFocus - 3;
    if (navPressed(input, B::DDown, B::LStickD, B::RStickD))
        m_padFocus = (m_padFocus >= 9) ? m_padFocus - 9 : m_padFocus + 3;
    m_padFocus = std::clamp(m_padFocus, 0, 11);
    if (input.isDown(B::A)) press(m_padFocus);
    if (input.isDown(B::Y)) handlePadKey(-1);
}

void MathLockOverlay::handleInput(nxui::Input& input) {
    if (!m_active) return;
    {
        using B = nxui::Button;
        uint32_t m = 0;
        if (input.isDown(B::A)) m |= 1u;
        if (input.isDown(B::B)) m |= 2u;
        if (input.isDown(B::X)) m |= 4u;
        if (input.isDown(B::Y)) m |= 8u;
        if (input.isDown(B::L)) m |= 16u;
        if (input.isDown(B::R)) m |= 32u;
        if (input.isDown(B::ZL)) m |= 64u;
        if (input.isDown(B::ZR)) m |= 128u;
        if (input.isDown(B::Plus)) m |= 256u;
        if (input.isDown(B::Minus)) m |= 512u;
        if (input.isDown(B::DUp)) m |= 1024u;
        if (input.isDown(B::DDown)) m |= 2048u;
        if (input.isDown(B::DLeft)) m |= 4096u;
        if (input.isDown(B::DRight)) m |= 8192u;
        if (input.touchDown()) m |= 16384u;
        if (m) {
            bootTrace("in m=0x%04x ph=%d ch=%d pad=%d wr=%d st=%d tx=%.0f ty=%.0f", m,
                      static_cast<int>(m_phase), m_choiceFocus, m_padFocus,
                      m_waitRelease ? 1 : 0, m_suppressOpenTouch ? 1 : 0,
                      input.touchX(), input.touchY());
        }
    }

    // Drop the button that opened us (swipe tap / A) until released.
    if (m_waitRelease) {
        using B = nxui::Button;
        const bool stillHeld =
            input.isHeld(B::A) || input.isHeld(B::B) || input.isHeld(B::X) ||
            input.isHeld(B::Y) || input.isHeld(B::Plus) || input.isHeld(B::Minus) ||
            input.isHeld(B::L) || input.isHeld(B::R) ||
            input.isHeld(B::ZL) || input.isHeld(B::ZR);
        if (stillHeld) return;
        m_waitRelease = false;
    }
    // Ignore the touch contact that was already down when the gate opened.
    if (m_suppressOpenTouch) {
        if (input.isTouching() || input.touchDown()) {
            if (input.touchUp() || !input.isTouching()) m_suppressOpenTouch = false;
        } else {
            m_suppressOpenTouch = false;
        }
    }
    const bool touchLive = !m_suppressOpenTouch;
    using B = nxui::Button;

    // Companion pet controls (available while answering and during feedback).
    if (m_phase == Phase::Answering || m_phase == Phase::Feedback) {
        if (input.isDown(B::X)) feedPet();
        if (input.isDown(B::L)) switchPet(-1);
        if (input.isDown(B::R)) switchPet(1);
    }
    if (m_phase == Phase::Answering) {
        if (input.isDown(B::ZL)) {
            openDex();
            return;
        }
        if (input.isDown(B::Minus)) {
            openReviewList();
            return;
        }
    }

    switch (m_phase) {
    case Phase::Feedback:
        if (m_phaseTimer > 0.25f &&
            ((touchLive && input.touchDown()) || input.isDown(B::A) || input.isDown(B::Plus))) {
            m_feedbackLeft = 0.f;
            advanceAfterFeedback();
        }
        return;
    case Phase::RoundFailed:
        if ((touchLive && input.touchDown()) || input.isDown(B::A) || input.isDown(B::Plus))
            startRound();
        return;
    case Phase::Unlocked:
        return;
    case Phase::ParentPin:
        if (input.isDown(B::B) || input.isDown(B::Minus)) {
            m_phase = Phase::Answering;
            m_input.clear();
            m_toast.clear();
            m_toastLeft = 0.f;
            return;
        }
        handlePadInput(input, touchLive);
        return;
    case Phase::ParentSetup:
        if (input.isDown(B::B) || input.isDown(B::Minus)) {
            m_input.clear();
            m_pinFirst.clear();
            m_pinStage = 0;
            m_phase = m_pinChange ? Phase::ParentMenu : Phase::Answering;
            return;
        }
        handlePadInput(input, touchLive);
        return;
    case Phase::ParentMenu:
        handleParentMenuInput(input, touchLive);
        return;
    case Phase::Dex:
        handleDexInput(input, touchLive);
        return;
    case Phase::ReviewList:
        handleReviewListInput(input, touchLive);
        return;
    case Phase::ReviewQuiz:
        handleReviewQuizInput(input, touchLive);
        return;
    case Phase::ReviewFeedback:
        if (m_phaseTimer > 0.25f &&
            ((touchLive && input.touchDown()) || input.isDown(B::A) || input.isDown(B::Plus))) {
            advanceReviewFeedback();
        }
        return;
    case Phase::Answering:
        break;
    }

    if (touchLive && input.touchDown() && hitPetPanel(input.touchX(), input.touchY())) {
        feedPet();
        return;
    }
    if (touchLive && input.touchDown() && hitParentButton(input.touchX(), input.touchY())) {
        openParentGate();
        return;
    }

    if (m_q.answer_type == ML_ANSWER_CHOICE) {
        if (touchLive && input.touchDown()) {
            const int hit = hitChoice(input.touchX(), input.touchY());
            if (hit >= 0) {
                m_choiceFocus = hit;
                submitAnswer(hit + 1);
            }
            return;
        }
        // 2x2 grid: Left/Right swaps the column, Up/Down swaps the row
        // (the old linear "+1/-1" made Down from A land on B, right of it).
        if (navPressed(input, B::DLeft, B::LStickL, B::RStickL) ||
            navPressed(input, B::DRight, B::LStickR, B::RStickR))
            m_choiceFocus ^= 1;
        if (navPressed(input, B::DUp, B::LStickU, B::RStickU) ||
            navPressed(input, B::DDown, B::LStickD, B::RStickD))
            m_choiceFocus ^= 2;
        if (input.isDown(B::A)) submitAnswer(m_choiceFocus + 1);
        return;
    }

    handlePadInput(input, touchLive);
}

void MathLockOverlay::update(float dt) {
    if (!m_active) return;
    m_phaseTimer += dt;
    m_petAnim += dt;
    if (m_petAnim > 3600.f) m_petAnim = std::fmod(m_petAnim, 3600.f);
    if (m_feedPulse > 0.f) m_feedPulse = std::max(0.f, m_feedPulse - dt * 2.2f);
    if (m_shake > 0.f) m_shake = std::max(0.f, m_shake - dt * 4.f);
    if (m_toastLeft > 0.f) m_toastLeft = std::max(0.f, m_toastLeft - dt);

    if (m_phase == Phase::Feedback && m_feedbackLeft > 0.f) {
        m_feedbackLeft -= dt;
        if (m_feedbackLeft <= 0.f) {
            m_feedbackLeft = 0.f;
            advanceAfterFeedback();
            return;
        }
    }
    if (m_phase == Phase::ReviewFeedback && m_reviewFbLeft > 0.f) {
        m_reviewFbLeft -= dt;
        if (m_reviewFbLeft <= 0.f) {
            m_reviewFbLeft = 0.f;
            advanceReviewFeedback();
            return;
        }
    }
    if (m_phase == Phase::Unlocked && m_phaseTimer >= 1.6f) {
        finish(true);
        return;
    }
    if (m_phase == Phase::Answering && m_cfg.question_timeout_sec > 0 &&
        m_rt.question_deadline_ns != 0) {
        const uint64_t now = nowNs();
        if (now >= m_rt.question_deadline_ns) {
            // Timeout counts as a wrong answer in the core state machine.
            if (ml_state_tick(&m_rt, &m_cfg, now)) {
                m_wrong++;
                m_answered++;
                if (ml_review_add(&m_book, &m_q) >= 0)
                    ml_review_save(&m_book, kReviewPath);
                appendLedger("wrong", 0, m_q, m_q.prompt);
                m_feedbackCorrect = false;
                m_feedbackText = std::string("时间到，正确答案是 ") + answerText(m_q);
                m_phase = Phase::Feedback;
                m_phaseTimer = 0.f;
                m_feedbackLeft = 1.9f;
                m_shake = 1.f;
                m_pendingUnlock = m_rt.state == ML_PLAYING;
                m_pendingRoundFailed = !m_pendingUnlock &&
                    m_answered >= static_cast<int>(m_cfg.questions_per_unlock);
            }
        }
    }
}

/* ---------------- Pet rendering helpers ---------------- */

void MathLockOverlay::ensurePetTexture(nxui::Renderer& ren, int species) {
    species = std::clamp(species, 0, ML_PET_SPRITE_COUNT - 1);
    if (m_petTexSpecies == species && (m_petTex.valid() || m_petTexFailed)) return;

    // 96x(96*8) RGBA8 atlas: one row-band per animation frame.
    static uint8_t atlas[ML_PET_SPRITE_W * ML_PET_SPRITE_H * ML_PET_ANIM_FRAMES * 4];
    static uint16_t framePx[ML_PET_SPRITE_W * ML_PET_SPRITE_H];
    constexpr int kPixels = ML_PET_SPRITE_W * ML_PET_SPRITE_H;
    for (int f = 0; f < ML_PET_ANIM_FRAMES; ++f) {
        ml_pet_sprite_decode_frame(static_cast<uint8_t>(species), static_cast<uint8_t>(f), framePx);
        uint8_t* dst = atlas + static_cast<size_t>(f) * kPixels * 4;
        for (int i = 0; i < kPixels; ++i) {
            const uint16_t p = framePx[i];
            dst[i * 4 + 0] = static_cast<uint8_t>((p & 0xF) * 17);
            dst[i * 4 + 1] = static_cast<uint8_t>(((p >> 4) & 0xF) * 17);
            dst[i * 4 + 2] = static_cast<uint8_t>(((p >> 8) & 0xF) * 17);
            dst[i * 4 + 3] = static_cast<uint8_t>(((p >> 12) & 0xF) * 17);
        }
    }
    bootTrace("pet texture: decode done species=%d, uploading", species);
    if (m_petTex.loadFromPixels(ren.gpu(), ren, atlas,
                                ML_PET_SPRITE_W, ML_PET_SPRITE_H * ML_PET_ANIM_FRAMES)) {
        m_petTexSpecies = species;
        m_petTexFailed = false;
        bootTrace("pet texture: uploaded ok");
    } else {
        // Remember the failure for this species too, otherwise every frame
        // retries the upload (stalls the frame + spams the log).
        m_petTexSpecies = species;
        m_petTexFailed = true;
        bootTrace("pet texture: upload FAILED");
        DebugLog::log("[mathlock] pet texture load failed species=%d", species);
    }
}

void MathLockOverlay::drawPetSprite(nxui::Renderer& ren, float cx, float cy, float size,
                                    float alpha, int species) {
    if (species < 0 || species >= ML_PET_SPRITE_COUNT) species = currentPetSpecies();
    ensurePetTexture(ren, species);
    if (m_petTex.valid() && m_petTexSpecies == species) {
        const float mood = petMood01();
        const int frame = static_cast<int>(m_petAnim * (4.5f + 5.0f * mood)) % ML_PET_ANIM_FRAMES;
        const float bob = std::sin(m_petAnim * 2.6f) * std::max(2.f, size * 0.02f);
        const nxui::Rect dst{cx - size * 0.5f, cy - size * 0.5f + bob, size, size};
        ren.drawTextureSub(&m_petTex,
                           {0.f, static_cast<float>(frame * ML_PET_SPRITE_H),
                            static_cast<float>(ML_PET_SPRITE_W), static_cast<float>(ML_PET_SPRITE_H)},
                           dst, nxui::Color(1.f, 1.f, 1.f, alpha));
    } else {
        // Fallback placeholder so the panel still reads as a companion.
        ren.drawCircle({cx, cy}, size * 0.28f, nxui::Color(0.42f, 0.52f, 0.72f, alpha));
        ren.drawCircle({cx - size * 0.12f, cy - size * 0.06f}, size * 0.045f,
                       nxui::Color(0.06f, 0.08f, 0.12f, alpha));
        ren.drawCircle({cx + size * 0.12f, cy - size * 0.06f}, size * 0.045f,
                       nxui::Color(0.06f, 0.08f, 0.12f, alpha));
    }
}

/* ---------------- Rendering ---------------- */

void MathLockOverlay::drawBackdrop(nxui::Renderer& ren) {
    ren.drawGradientRect({0.f, 0.f, m_canvasW, m_canvasH}, kBgTop, kBgBottom);
}

void MathLockOverlay::drawHeader(nxui::Renderer& ren, const char* title,
                                 const std::string& right) {
    const float shakeX = m_shake > 0.f ? std::sin(m_shake * 40.f) * 6.f * m_shake : 0.f;
    if (m_font) {
        m_font->draw(ren, title, {56.f + shakeX, 20.f}, kText, 1.f);
    }
    if (m_smallFont && !right.empty()) {
        const auto m = m_smallFont->measure(right);
        m_smallFont->draw(ren, right, {m_canvasW - 196.f - m.x, 32.f}, kMuted);
    }
}

void MathLockOverlay::drawProgressBar(nxui::Renderer& ren, float x, float y, float w, float h,
                                      float pct, const nxui::Color& fill) {
    pct = std::clamp(pct, 0.f, 1.f);
    ren.drawRoundedRect({x, y, w, h}, nxui::Color(1.f, 1.f, 1.f, 0.10f), h * 0.5f);
    if (pct > 0.01f)
        ren.drawRoundedRect({x, y, std::max(h, w * pct), h}, fill, h * 0.5f);
}

void MathLockOverlay::drawQuestionFor(nxui::Renderer& ren, const MlQuestion& q,
                                      bool showParentBtn) {
    const float shakeX = m_shake > 0.f ? std::sin(m_shake * 40.f) * 5.f * m_shake : 0.f;
    const nxui::Rect card{56.f + shakeX, kQuestionY, m_canvasW - 112.f, kQuestionH};
    ren.drawRoundedRect(card, kCard, 22.f);
    ren.drawRoundedRectOutline(card, kCardEdge, 22.f, 1.5f);

    auto* font = m_font;
    if (!font) return;
    const float areaX = card.x + 36.f;
    const float areaY = card.y + 16.f;
    const float areaW = card.width - 72.f;
    const float areaH = card.height - 32.f;
    const float baseH = std::max(12.f, font->measure("国字Ag").y);

    const float scales[] = {1.0f, 0.92f, 0.84f, 0.76f, 0.68f, 0.6f};
    for (float s : scales) {
        auto lines = wrapLines(font, q.prompt, areaW, s);
        const float lh = baseH * s * 1.2f;
        if (lines.size() * lh <= areaH || s <= 0.6f) {
            float y = areaY + (areaH - lines.size() * lh) * 0.5f;
            for (const auto& l : lines) {
                const auto m = font->measure(l);
                font->draw(ren, l, {areaX + (areaW - m.x * s) * 0.5f, y}, kText, s);
                y += lh;
            }
            break;
        }
    }

    // Parent PIN entry button (top-right pill).
    if (showParentBtn && (m_phase == Phase::Answering || m_phase == Phase::Feedback)) {
        const nxui::Rect pr{m_canvasW - 176.f, 18.f, 120.f, 42.f};
        ren.drawRoundedRect(pr, nxui::Color(0.12f, 0.15f, 0.21f, 0.95f), 21.f);
        ren.drawRoundedRectOutline(pr, kCardEdge, 21.f, 1.f);
        drawTextCentered(ren, m_smallFont ? m_smallFont : font, "家长", pr.x + pr.width * 0.5f,
                         pr.y + pr.height * 0.5f, kMuted, 0.95f);
    }
}

void MathLockOverlay::drawQuestion(nxui::Renderer& ren) {
    drawQuestionFor(ren, m_q, true);
}

void MathLockOverlay::drawChoicesFor(nxui::Renderer& ren, const MlQuestion& q, int focus,
                                     bool active) {
    auto* font = m_font;
    if (!font) return;
    const float x0 = kAreaX, y0 = 250.f;
    const float w = (kAreaW - 16.f) * 0.5f;
    const float h = 150.f, gapY = 16.f;
    const float baseH = std::max(12.f, font->measure("国字Ag").y);

    for (int i = 0; i < 4; i++) {
        const nxui::Rect r{x0 + (i % 2) * (w + 16.f), y0 + (i / 2) * (h + gapY), w, h};
        const bool focus = (i == focus) && active;
        ren.drawRoundedRect(r, focus ? kKeyFocus : kKey, 18.f);
        ren.drawRoundedRectOutline(r, focus ? nxui::Color(0.8f, 0.9f, 1.f, 0.9f) : kCardEdge,
                                   18.f, focus ? 2.f : 1.f);

        const float cx = r.x + 44.f;
        const float cy = r.y + r.height * 0.5f;
        ren.drawCircle({cx, cy}, 21.f,
                       focus ? nxui::Color(1.f, 1.f, 1.f, 0.95f) : nxui::Color(0.28f, 0.34f, 0.44f, 1.f));
        char letter[2] = {static_cast<char>('A' + i), 0};
        drawTextCentered(ren, font, letter, cx, cy,
                         focus ? nxui::Color(0.10f, 0.22f, 0.42f, 1.f) : kText, 0.82f);

        const float tx = r.x + 78.f;
        const float tw = r.width - 96.f;
        const float scales[] = {1.0f, 0.9f, 0.82f, 0.74f, 0.66f};
        for (float s : scales) {
            auto lines = wrapLines(font, q.options[i], tw, s);
            const float lh = baseH * s * 1.12f;
            if ((lines.size() <= 3 && lines.size() * lh <= r.height - 18.f) || s <= 0.66f) {
                float y = r.y + (r.height - lines.size() * lh) * 0.5f;
                for (const auto& l : lines) {
                    font->draw(ren, l, {tx, y}, kText, s);
                    y += lh;
                }
                break;
            }
        }
    }
}

void MathLockOverlay::drawChoices(nxui::Renderer& ren) {
    drawChoicesFor(ren, m_q, m_choiceFocus, m_phase == Phase::Answering);
}

void MathLockOverlay::drawNumberPad(nxui::Renderer& ren, const std::string& value,
                                    bool masked, bool fullCanvas) {
    auto* font = m_font;
    if (!font) return;
    const PadGeom g = padGeom(fullCanvas);

    const nxui::Rect box{g.boxX, g.boxY, g.boxW, g.boxH};
    ren.drawRoundedRect(box, nxui::Color(0.10f, 0.125f, 0.18f, 0.95f), 16.f);
    ren.drawRoundedRectOutline(box, kCardEdge, 16.f, 1.5f);

    std::string shown;
    if (masked) shown.assign(value.size(), '*');
    else shown = value;
    const float cx = box.x + box.width * 0.5f;
    const float cy = box.y + box.height * 0.5f;
    if (shown.empty()) {
        drawTextCentered(ren, m_smallFont ? m_smallFont : font,
                         masked ? "请输入家长密码" : "在这里输入答案", cx, cy, kMuted, 0.95f);
    } else {
        drawTextCentered(ren, font, shown + (masked ? "" : "_"), cx, cy, kText, 1.05f);
    }

    for (int i = 0; i < 12; i++) {
        const nxui::Rect r{g.keyX + (i % 3) * (g.keyW + g.gap),
                           g.keyY + (i / 3) * (g.keyH + g.gap), g.keyW, g.keyH};
        const bool focus = (i == m_padFocus);
        ren.drawRoundedRect(r, focus ? kKeyFocus : kKey, 14.f);
        ren.drawRoundedRectOutline(r, focus ? nxui::Color(0.8f, 0.9f, 1.f, 0.85f) : kCardEdge,
                                   14.f, focus ? 2.f : 1.f);
        const char* label = kPadLabels[i];
        const bool chinese = (i == 11);
        auto* f = chinese ? (m_smallFont ? m_smallFont : font) : font;
        drawTextCentered(ren, f, label, r.x + r.width * 0.5f, r.y + r.height * 0.5f,
                         kText, 0.95f);
    }
}

void MathLockOverlay::drawPetPanel(nxui::Renderer& ren) {
    if (!m_featPet) return;
    auto* font = m_font;
    auto* small = m_smallFont ? m_smallFont : m_font;
    if (!font || !small) return;

    const nxui::Rect panel{kPanelX, kPanelY, kPanelW, kPanelH};
    ren.drawRoundedRect(panel, kCard, 22.f);
    ren.drawRoundedRectOutline(panel, kCardEdge, 22.f, 1.5f);

    const uint32_t nowSec = static_cast<uint32_t>(std::time(nullptr));
    const float cx = kPanelX + kPanelW * 0.5f;

    // Stars bank line: gold dot + count on the left, today's gain on the right.
    ren.drawCircle({kPanelX + 28.f, kPanelY + 26.f}, 9.f, kStar);
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%u", static_cast<unsigned>(m_pet.stars_bank));
    font->draw(ren, buf, {kPanelX + 44.f, kPanelY + 12.f}, kText, 0.95f);
    std::snprintf(buf, sizeof(buf), "今日+%u", static_cast<unsigned>(m_rt.today_stars));
    const auto bm = small->measure(buf);
    small->draw(ren, buf, {kPanelX + kPanelW - 14.f - bm.x, kPanelY + 16.f}, kMuted, 0.85f);

    // Companion sprite (bobs idle, pulses when fed).
    const float size = 192.f * (1.f + 0.10f * m_feedPulse);
    drawPetSprite(ren, cx, kPanelY + 122.f, size);

    // Name.
    drawTextCentered(ren, font, petSpeciesCn(currentPetSpecies()), cx, kPanelY + 244.f, kText, 0.95f);

    // Level + growth bar.
    std::snprintf(buf, sizeof(buf), "Lv.%u  成长 %u%%",
                  static_cast<unsigned>(ml_pet_level(&m_pet)),
                  static_cast<unsigned>(ml_pet_level_progress(&m_pet)));
    drawTextCentered(ren, small, buf, cx, kPanelY + 268.f, kStar, 0.74f);
    drawProgressBar(ren, kPanelX + 24.f, kPanelY + 280.f, kPanelW - 48.f, 6.f,
                    ml_pet_level_progress(&m_pet) / 100.f, kStar);

    // Mood line.
    const float mood = petMood01();
    const char* moodText = mood >= 0.8f ? "心情超好" : (mood >= 0.5f ? "心情不错" : "有点饿了，喂喂它吧");
    drawTextCentered(ren, small, moodText, cx, kPanelY + 302.f,
                     mood >= 0.5f ? kMuted : kWarn, 0.78f);

    // Collection counter + controls hint.
    std::snprintf(buf, sizeof(buf), "图鉴 %u / %u",
                  static_cast<unsigned>(m_pet.unlocked_count), static_cast<unsigned>(ML_PET_SPRITE_COUNT));
    drawTextCentered(ren, small, buf, cx, kPanelY + 325.f, kMuted, 0.76f);
    drawTextCentered(ren, small, "X 喂食 · L/R 换伙伴", cx, kPanelY + 345.f, kMuted, 0.68f);
}

void MathLockOverlay::drawFeedback(nxui::Renderer& ren) {
    auto* font = m_font ? m_font : m_smallFont;
    if (!font || m_feedbackText.empty()) return;
    const float scale = 1.1f;
    const auto m = font->measure(m_feedbackText);
    const float pillW = m.x * scale + 72.f;
    const float pillH = 58.f;
    const nxui::Rect pill{(m_canvasW - pillW) * 0.5f, kFeedbackY, pillW, pillH};
    ren.drawRoundedRect(pill, m_feedbackCorrect ? kGoodBg : kWarnBg, 29.f);
    ren.drawRoundedRectOutline(pill, m_feedbackCorrect ? kGood : kWarn, 29.f, 1.8f);
    drawTextCentered(ren, font, m_feedbackText, m_canvasW * 0.5f, pill.y + pillH * 0.5f,
                     m_feedbackCorrect ? kGood : kWarn, scale);
}

void MathLockOverlay::drawToast(nxui::Renderer& ren, const std::string& msg) {
    auto* font = m_smallFont ? m_smallFont : m_font;
    if (!font || msg.empty()) return;
    const auto m = font->measure(msg);
    const float pillW = m.x + 44.f;
    const float pillH = 44.f;
    const float toastY = (m_phase == Phase::ParentMenu) ? (m_canvasH - 52.f) : (kFeedbackY + 6.f);
    const nxui::Rect pill{(m_canvasW - pillW) * 0.5f, toastY, pillW, pillH};
    ren.drawRoundedRect(pill, nxui::Color(0.14f, 0.17f, 0.24f, 0.96f), 22.f);
    drawTextCentered(ren, font, msg, m_canvasW * 0.5f, pill.y + pillH * 0.5f, kText, 1.f);
}

void MathLockOverlay::drawRoundFailed(nxui::Renderer& ren) {
    drawBackdrop(ren);
    const nxui::Rect card{(m_canvasW - 840.f) * 0.5f, (m_canvasH - 320.f) * 0.5f, 840.f, 320.f};
    ren.drawRoundedRect(card, kCard, 26.f);
    ren.drawRoundedRectOutline(card, kCardEdge, 26.f, 1.5f);
    auto* font = m_font;
    auto* small = m_smallFont ? m_smallFont : m_font;
    const float cx = m_canvasW * 0.5f;
    if (font) {
        drawTextCentered(ren, font, "这一轮还没通过", cx, card.y + 74.f, kText, 1.2f);
        char line[128];
        std::snprintf(line, sizeof(line), "答对 %d 题，需要至少 %u 题才能解锁",
                      m_roundCorrect, static_cast<unsigned>(m_cfg.min_correct_to_play));
        drawTextCentered(ren, font, line, cx, card.y + 158.f, kWarn, 1.0f);
    }
    if (small) {
        drawTextCentered(ren, small, "别着急，我们再来一轮", cx, card.y + 216.f, kMuted, 1.f);
        drawTextCentered(ren, small, "按 A 或点击屏幕继续", cx, card.y + 270.f, kMuted, 0.95f);
    }
}

void MathLockOverlay::drawUnlocked(nxui::Renderer& ren) {
    drawBackdrop(ren);
    auto* font = m_font;
    auto* small = m_smallFont ? m_smallFont : m_font;
    if (!font) return;

    // Companion on the left, reward summary on the right.
    if (m_featPet) drawPetSprite(ren, m_canvasW * 0.5f - 250.f, m_canvasH * 0.5f - 16.f, 288.f);
    const float tx = m_canvasW * 0.5f - 60.f;
    font->draw(ren, "太棒了，解锁成功！", {tx, 196.f}, kGood, 1.3f);

    char line[128];
    std::snprintf(line, sizeof(line), "这一轮答对 %d 题", m_correct);
    font->draw(ren, line, {tx, 286.f}, kText, 1.0f);

    if (small) {
        std::snprintf(line, sizeof(line), "这轮得到 %d 颗星 · 今日共 %u 颗",
                      m_roundStars, static_cast<unsigned>(m_rt.today_stars));
        ren.drawCircle({tx + 9.f, 360.f}, 9.f, kStar);
        small->draw(ren, line, {tx + 28.f, 346.f}, kStar, 0.95f);

        std::snprintf(line, sizeof(line), "%s 心情不错", petSpeciesCn(currentPetSpecies()));
        small->draw(ren, line, {tx, 396.f}, kMuted, 0.9f);

        small->draw(ren, m_resume ? "正在回到游戏…" : "正在进入主菜单…",
                    {tx, 468.f}, kMuted, 0.95f);
    }
}

void MathLockOverlay::drawParent(nxui::Renderer& ren) {
    drawBackdrop(ren);
    drawHeader(ren, "家长解锁", "输入家长密码");
    auto* font = m_font;
    auto* small = m_smallFont ? m_smallFont : m_font;
    if (font) {
        drawTextCentered(ren, font, "请输入家长密码", m_canvasW * 0.5f, 196.f, kText, 1.1f);
    }
    drawNumberPad(ren, m_input, true, true);
    if (m_toastLeft > 0.f && !m_toast.empty()) drawToast(ren, m_toast);
    if (small) {
        const char* hint = "输入后按 确定 · B 键返回答题";
        const auto m = small->measure(hint);
        small->draw(ren, hint, {(m_canvasW - m.x) * 0.5f, m_canvasH - 34.f}, kMuted);
    }
}

void MathLockOverlay::drawParentSetup(nxui::Renderer& ren) {
    drawBackdrop(ren);
    const bool change = m_pinChange;
    drawHeader(ren, change ? "修改家长密码" : "设置家长密码",
               m_pinStage == 0 ? "输入新密码" : "再输入一次");
    auto* font = m_font;
    auto* small = m_smallFont ? m_smallFont : m_font;
    const float cx = m_canvasW * 0.5f;
    if (font) {
        drawTextCentered(ren, font,
                         m_pinStage == 0 ? "请输入 4~6 位家长密码" : "请再输入一次确认",
                         cx, 190.f, kText, 1.1f);
    }
    drawNumberPad(ren, m_input, true, true);
    if (m_toastLeft > 0.f && !m_toast.empty()) drawToast(ren, m_toast);
    if (small) {
        const char* hint = "输入后按 确定 · B 键取消";
        const auto m = small->measure(hint);
        small->draw(ren, hint, {(m_canvasW - m.x) * 0.5f, m_canvasH - 34.f}, kMuted);
    }
}

void MathLockOverlay::drawParentMenu(nxui::Renderer& ren) {
    drawBackdrop(ren);
    drawHeader(ren, "家长设置", "方向键调整 · A 确认 · B 返回");
    auto* small = m_smallFont ? m_smallFont : m_font;
    if (!small) return;
    for (int i = 0; i < PR_COUNT; i++) {
        const nxui::Rect r{kMenuX, kMenuY0 + i * kMenuRowH + 2.f, kMenuW, kMenuRowH - 4.f};
        const bool sel = i == m_menuSel;
        ren.drawRoundedRect(r, sel ? nxui::Color(0.17f, 0.24f, 0.36f, 0.96f)
                                   : nxui::Color(0.09f, 0.115f, 0.165f, 0.92f), 10.f);
        ren.drawRoundedRectOutline(r, sel ? nxui::Color(0.55f, 0.72f, 0.95f, 0.85f) : kCardEdge,
                                   10.f, sel ? 1.8f : 1.f);
        if (sel) ren.drawCircle({kMenuX + 18.f, r.y + r.height * 0.5f}, 5.f, kStar);
        small->draw(ren, parentRowLabel(i), {kMenuX + 34.f, r.y + 6.f},
                    sel ? kText : kMuted, 0.92f);
        const std::string val = parentRowValue(i);
        if (!val.empty()) {
            const auto vm = small->measure(val);
            small->draw(ren, val, {kMenuX + kMenuW - 22.f - vm.x, r.y + 6.f},
                        sel ? kStar : kMuted, 0.92f);
        }
    }
    if (m_toastLeft > 0.f && !m_toast.empty()) drawToast(ren, m_toast);
}

void MathLockOverlay::drawDex(nxui::Renderer& ren) {
    drawBackdrop(ren);
    char right[96];
    std::snprintf(right, sizeof(right), "已收集 %u / %u",
                  static_cast<unsigned>(m_pet.unlocked_count),
                  static_cast<unsigned>(ML_PET_SPRITE_COUNT));
    drawHeader(ren, "伙伴图鉴", right);
    auto* small = m_smallFont ? m_smallFont : m_font;
    if (!small) return;
    const bool unlocked = m_dexIndex < m_pet.unlocked_count;
    const nxui::Rect card{(m_canvasW - 760.f) * 0.5f, 96.f, 760.f, 470.f};
    ren.drawRoundedRect(card, kCard, 26.f);
    ren.drawRoundedRectOutline(card, kCardEdge, 26.f, 1.5f);
    const float cx = m_canvasW * 0.5f;
    const float cy = card.y + 190.f;
    if (unlocked) {
        drawPetSprite(ren, cx, cy, 300.f, 1.f, m_dexIndex);
    } else {
        ren.drawCircle({cx, cy}, 96.f, nxui::Color(0.10f, 0.115f, 0.15f, 1.f));
        drawTextCentered(ren, m_font ? m_font : small, "?", cx, cy,
                         nxui::Color(0.32f, 0.36f, 0.44f, 1.f), 2.4f);
    }
    if (unlocked)
        drawTextCentered(ren, m_font ? m_font : small, petSpeciesCn(m_dexIndex), cx,
                         card.y + 366.f, kText, 1.1f);
    else
        drawTextCentered(ren, m_font ? m_font : small, "???", cx, card.y + 366.f, kMuted, 1.1f);

    const MlPetSpecies* sp = ml_pet_species(static_cast<uint8_t>(m_dexIndex));
    const unsigned dexId = sp ? static_cast<unsigned>(sp->dex_id) : 0u;
    char info[160];
    if (unlocked) {
        const bool cur = m_dexIndex == currentPetSpecies();
        std::snprintf(info, sizeof(info), "No.%03u · %s · Lv.%u", dexId,
                      cur ? "当前伙伴" : "已收集", static_cast<unsigned>(ml_pet_level(&m_pet)));
        drawTextCentered(ren, small, info, cx, card.y + 414.f, cur ? kGood : kMuted, 0.95f);
    } else {
        const int need = std::max(0,
            (m_dexIndex - 2) * static_cast<int>(ML_PET_FEEDS_PER_UNLOCK) -
            static_cast<int>(m_pet.total_feeds));
        std::snprintf(info, sizeof(info), "No.%03u · 未解锁 · 再喂食 %d 次", dexId, need);
        drawTextCentered(ren, small, info, cx, card.y + 414.f, kWarn, 0.95f);
    }

    // Dots strip: one dot per species, star for the one being viewed.
    const float dotGap = 26.f;
    const float x0 = cx - (ML_PET_SPRITE_COUNT - 1) * dotGap * 0.5f;
    for (int i = 0; i < ML_PET_SPRITE_COUNT; i++) {
        const float dx = x0 + i * dotGap;
        const bool own = i < m_pet.unlocked_count;
        if (i == m_dexIndex) ren.drawCircle({dx, 588.f}, 9.f, kStar);
        else ren.drawCircle({dx, 588.f}, 6.f,
                            own ? kGood : nxui::Color(0.25f, 0.29f, 0.36f, 1.f));
    }

    const float by = m_canvasH - 82.f;
    auto pill = [&](float pcx, float w, const char* label) {
        const nxui::Rect r{pcx - w * 0.5f, by, w, 48.f};
        ren.drawRoundedRect(r, nxui::Color(0.12f, 0.15f, 0.21f, 0.95f), 24.f);
        ren.drawRoundedRectOutline(r, kCardEdge, 24.f, 1.f);
        drawTextCentered(ren, small, label, pcx, by + 24.f, kText, 0.95f);
    };
    pill(m_canvasW / 3.f, 200.f, "上一只");
    pill(m_canvasW * 0.5f, 180.f, "返回");
    pill(m_canvasW * 2.f / 3.f, 200.f, "下一只");
    if (m_toastLeft > 0.f && !m_toast.empty()) drawToast(ren, m_toast);
}

void MathLockOverlay::drawReviewList(nxui::Renderer& ren) {
    drawBackdrop(ren);
    char right[96];
    std::snprintf(right, sizeof(right), "共 %u 题 · 答对就移除",
                  static_cast<unsigned>(m_book.count));
    drawHeader(ren, "错题本", right);
    auto* font = m_font;
    auto* small = m_smallFont ? m_smallFont : m_font;
    if (!font || !small) return;
    const float baseH = std::max(12.f, font->measure("国字Ag").y);
    const int base = (m_listSel / 6) * 6;
    for (int r = 0; r < 6; r++) {
        const int idx = base + r;
        if (idx >= static_cast<int>(m_book.count)) break;
        const MlReviewItem& it = m_book.items[idx];
        const nxui::Rect row{60.f, 118.f + r * 84.f, m_canvasW - 120.f, 74.f};
        const bool sel = idx == m_listSel;
        ren.drawRoundedRect(row, sel ? kKeyFocus : kCard, 16.f);
        ren.drawRoundedRectOutline(row, sel ? nxui::Color(0.8f, 0.9f, 1.f, 0.9f) : kCardEdge,
                                   16.f, sel ? 2.f : 1.f);
        const float sc = 0.95f;
        auto lines = wrapLines(font, it.prompt, row.width - 210.f, sc);
        const float lh = baseH * sc * 1.1f;
        const size_t show = std::min<size_t>(lines.size(), 2);
        float y = row.y + (row.height - show * lh) * 0.5f;
        for (size_t li = 0; li < show; li++) {
            font->draw(ren, lines[li], {row.x + 24.f, y}, kText, sc);
            y += lh;
        }
        char meta[64];
        const char* subj = it.subject ? ml_subject_name(it.subject) : "综合";
        std::snprintf(meta, sizeof(meta), "%s · 错 %u 次", subj,
                      static_cast<unsigned>(it.wrong_count));
        const auto mm = small->measure(meta);
        small->draw(ren, meta,
                    {row.x + row.width - 20.f - mm.x, row.y + (row.height - mm.y) * 0.5f},
                    kWarn, 0.85f);
    }
    const float by = m_canvasH - 82.f;
    auto pill = [&](float pcx, float w, const char* label) {
        const nxui::Rect r{pcx - w * 0.5f, by, w, 48.f};
        ren.drawRoundedRect(r, nxui::Color(0.12f, 0.15f, 0.21f, 0.95f), 24.f);
        ren.drawRoundedRectOutline(r, kCardEdge, 24.f, 1.f);
        drawTextCentered(ren, small, label, pcx, by + 24.f, kText, 0.95f);
    };
    pill(m_canvasW * 0.25f, 240.f, "A 开始重考");
    pill(m_canvasW * 0.75f, 200.f, "B 返回");
    if (m_toastLeft > 0.f && !m_toast.empty()) drawToast(ren, m_toast);
}

void MathLockOverlay::drawReviewQuiz(nxui::Renderer& ren) {
    drawBackdrop(ren);
    char right[128];
    std::snprintf(right, sizeof(right), "还剩 %u 道错题",
                  static_cast<unsigned>(m_book.count));
    drawHeader(ren, "错题重考", right);
    drawQuestionFor(ren, m_reviewQ, false);
    if (m_reviewQ.answer_type == ML_ANSWER_CHOICE)
        drawChoicesFor(ren, m_reviewQ, m_choiceFocus, m_phase == Phase::ReviewQuiz);
    else
        drawNumberPad(ren, m_input, false, false);

    if (m_phase == Phase::ReviewFeedback) {
        auto* font = m_font ? m_font : m_smallFont;
        if (font && !m_reviewFbText.empty()) {
            const float scale = 1.05f;
            const auto m = font->measure(m_reviewFbText);
            const float pillW = m.x * scale + 72.f;
            const float pillH = 58.f;
            const nxui::Rect pill{(m_canvasW - pillW) * 0.5f, kFeedbackY, pillW, pillH};
            ren.drawRoundedRect(pill, m_reviewFbOk ? kGoodBg : kWarnBg, 29.f);
            ren.drawRoundedRectOutline(pill, m_reviewFbOk ? kGood : kWarn, 29.f, 1.8f);
            drawTextCentered(ren, font, m_reviewFbText, m_canvasW * 0.5f, pill.y + pillH * 0.5f,
                             m_reviewFbOk ? kGood : kWarn, scale);
        }
    } else if (m_toastLeft > 0.f && !m_toast.empty()) {
        drawToast(ren, m_toast);
    }
    if (m_smallFont && m_phase != Phase::ReviewFeedback) {
        const char* hint = "方向键选择 · A 确认 · B 退出重考";
        const auto m = m_smallFont->measure(hint);
        m_smallFont->draw(ren, hint, {(m_canvasW - m.x) * 0.5f, m_canvasH - 32.f}, kMuted);
    }
}

void MathLockOverlay::render(nxui::Renderer& ren) {
    if (!m_active) return;
    if (!m_traceFirstRender) {
        m_traceFirstRender = true;
        bootTrace("first render phase=%d pet=%d", static_cast<int>(m_phase), m_featPet ? 1 : 0);
    }
    switch (m_phase) {
    case Phase::RoundFailed:
        drawRoundFailed(ren);
        return;
    case Phase::Unlocked:
        drawUnlocked(ren);
        return;
    case Phase::ParentPin:
        drawParent(ren);
        return;
    case Phase::ParentSetup:
        drawParentSetup(ren);
        return;
    case Phase::ParentMenu:
        drawParentMenu(ren);
        return;
    case Phase::Dex:
        drawDex(ren);
        return;
    case Phase::ReviewList:
        drawReviewList(ren);
        return;
    case Phase::ReviewQuiz:
    case Phase::ReviewFeedback:
        drawReviewQuiz(ren);
        return;
    default:
        break;
    }

    drawBackdrop(ren);
    char right[180];
    const int shown = std::min(m_answered + 1, static_cast<int>(m_cfg.questions_per_unlock));
    std::snprintf(right, sizeof(right), "%s%s · 第 %d / %u 题 · 答对 %d",
                  m_qIsReview ? "错题复习 · " : "",
                  ml_subject_name(m_q.subject), shown,
                  static_cast<unsigned>(m_cfg.questions_per_unlock), m_correct);
    drawHeader(ren, "学习解锁", right);
    drawQuestion(ren);
    if (m_q.answer_type == ML_ANSWER_CHOICE) drawChoices(ren);
    else drawNumberPad(ren, m_input, false, false);
    drawPetPanel(ren);

    if (m_phase == Phase::Feedback) {
        drawFeedback(ren);
    } else if (m_toastLeft > 0.f && !m_toast.empty()) {
        drawToast(ren, m_toast);
    }

    if (m_smallFont && m_phase != Phase::Feedback && !(m_toastLeft > 0.f && !m_toast.empty())) {
        const char* hint = m_featPet
            ? "方向键移动 · A 确认 · X 喂食 · L/R 伙伴 · ZL 图鉴 · - 错题本"
            : "方向键移动 · A 确认 · 也可以直接触摸屏幕";
        const float hs = m_featPet ? 0.85f : 1.f;
        const auto m = m_smallFont->measure(hint);
        m_smallFont->draw(ren, hint, {(m_canvasW - m.x * hs) * 0.5f, m_canvasH - 32.f}, kMuted, hs);
    }
}

} // namespace switchu::mathlock
