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

/// Tell the sync worker the console is entering/leaving system sleep. While
/// asleep the worker does no socket/nifm I/O: in-flight network work across
/// the sleep boundary has caused wake hangs on hardware. Called from the menu
/// UI thread's sleep/wake handlers.
void syncSetAsleep(bool asleep);

} // namespace switchu::mathlock
