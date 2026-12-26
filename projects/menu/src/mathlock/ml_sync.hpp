#pragma once

namespace switchu::mathlock {

/// Starts the background NAS sync thread (LAN only):
///   - POST /api/v1/device/heartbeat every 15 s (NAS panel online indicator)
///   - POST /api/v1/device/ledger   (incremental ledger.jsonl upload, idempotent)
///   - GET  /api/v1/device/meta     (config.ini / question bank / menu OTA downlink)
///   - POST /api/v1/device/log      (tail of sync.log for remote debugging)
/// Idempotent and non-blocking. Safe to call before or after the gate opens
/// (also callable while the gate stays disabled, so the panel still sees the
/// console online). The thread owns all its network state; the UI thread only
/// reads the result files (config.ini, questions.*, ota_note.txt).
void syncEnsureStarted();

} // namespace switchu::mathlock
