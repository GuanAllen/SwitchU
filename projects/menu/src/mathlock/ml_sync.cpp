// LAN-only sync worker for the MathLock gate running inside the SwitchU menu.
// Protocol is byte-compatible with the old sysmodule sync client (NAS app.py):
//   device_token.txt : 48-hex device token (required; hot-reloaded every 30 s)
//   server.txt       : optional "ip" or "ip:port" (default 192.168.1.19:8000)
//   ledger.sync      : byte offset of ledger.jsonl already accepted by NAS
//   sync_state.txt   : config_version / bank_version / ota_version / menu_ota_version
// New in the menu route: OTA delivers switch/SwitchU/bin/menu/main instead of
// the old boot2 exefs.nsp (the old /api/v1/device/ota/file is never fetched).

#include "ml_sync.hpp"

#include <switch.h>

#include <arpa/inet.h>
#include <cerrno>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <atomic>
#include <dirent.h>
#include <thread>
#include <unistd.h>

#include "core/DebugLog.hpp"

namespace switchu::mathlock {
namespace {

constexpr const char* kTokenPath    = "sdmc:/config/mathlock/device_token.txt";
constexpr const char* kServerPath   = "sdmc:/config/mathlock/server.txt";
constexpr const char* kLedgerPath   = "sdmc:/config/mathlock/ledger.jsonl";
constexpr const char* kOffsetPath   = "sdmc:/config/mathlock/ledger.sync";
constexpr const char* kStatePath    = "sdmc:/config/mathlock/sync_state.txt";
constexpr const char* kStateTmp     = "sdmc:/config/mathlock/sync_state.txt.tmp";
constexpr const char* kCfgPath      = "sdmc:/config/mathlock/config.ini";
constexpr const char* kCfgTmp       = "sdmc:/config/mathlock/config.ini.tmp";
constexpr const char* kTxtPath      = "sdmc:/config/mathlock/questions.txt";
constexpr const char* kTxtTmp       = "sdmc:/config/mathlock/questions.txt.tmp";
constexpr const char* kIdxPath      = "sdmc:/config/mathlock/questions.idx";
constexpr const char* kIdxTmp       = "sdmc:/config/mathlock/questions.idx.tmp";
constexpr const char* kMenuPath     = "sdmc:/switch/SwitchU/bin/menu/main";
constexpr const char* kMenuPrevPath = "sdmc:/switch/SwitchU/bin/menu/main.prev";
constexpr const char* kMenuTmpPath  = "sdmc:/switch/SwitchU/bin/menu/main.ota";
constexpr const char* kNotePath     = "sdmc:/config/mathlock/ota_note.txt";
constexpr const char* kLogPath      = "sdmc:/config/mathlock/sync.log";
constexpr const char* kTracePath    = "sdmc:/config/mathlock/boot_trace.log";
constexpr const char* kMenuLogPath  = "sdmc:/config/SwitchU/menu.log";
constexpr const char* kDaemonLogPath= "sdmc:/config/SwitchU/daemon.log";
constexpr const char* kCrashDir     = "sdmc:/atmosphere/crash_reports";

constexpr int         kDefaultPort = 8000;
constexpr const char* kClientName  = "switchu-menu";

constexpr int kHeartbeatSec = 15;
constexpr int kMetaSec      = 15;
constexpr int kOfflineRetry = 5;
constexpr int kMaxEvents    = 24;
constexpr uint64_t kMaxSmallFile  = 512u * 1024u;
constexpr uint64_t kMaxMenuOta    = 32u * 1024u * 1024u;
constexpr uint64_t kMenuOtaFloor  = 1024u * 1024u;
constexpr size_t kLogTail   = 8192;
constexpr uint64_t kLogMax  = 128u * 1024u;
constexpr int kLogRetrySec  = 10;

struct State {
    char host[64];
    int  port = kDefaultPort;
    char token[160];
    bool have_token = false;
    bool nifm_ok = false;
    bool sock_ok = false;
    Result init_nrc = 1;
    Result init_src = 1;
    int  cfg_ver = -1;
    char bank_ver[96] = {0};
    char ota_ver[64] = {0};
    char menu_ota_ver[64] = {0};
    uint64_t ledger_off = 0;
    uint32_t log_retry_tick = 0;
    char last_crash_name[128] = {0};
    // response headers captured by http_get_to_file
    int  hdr_cfg_ver = -1;
    char hdr_bank_ver[96] = {0};
    char hdr_ota_ver[64] = {0};
    char hdr_menu_ota_ver[64] = {0};
    // single-thread scratch buffers
    char hdr[1024];
    char resp[2048];
    char meta[1024];
    char body[12288];
    char line[4096];
    uint8_t dl[8192];
};

State g;
bool g_started = false;

void syncLog(const char* fmt, ...) {
    FILE* f = std::fopen(kLogPath, "a");
    if (!f) return;
    std::fputs("[sync] ", f);
    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(f, fmt, ap);
    va_end(ap);
    std::fputc('\n', f);
    std::fclose(f);
    va_list ap2;
    va_start(ap2, fmt);
    char buf[384];
    std::vsnprintf(buf, sizeof(buf), fmt, ap2);
    va_end(ap2);
    DebugLog::log("[mlsync] %s", buf);
}

void trimTail(char* s) {
    size_t n = std::strlen(s);
    while (n && (s[n - 1] == '\n' || s[n - 1] == '\r' || s[n - 1] == ' ' || s[n - 1] == '\t'))
        s[--n] = '\0';
}

void loadServer() {
    constexpr const char* kDefaultHost = "192.168.1.19";
    std::snprintf(g.host, sizeof(g.host), "%s", kDefaultHost);
    g.port = kDefaultPort;
    FILE* f = std::fopen(kServerPath, "rb");
    if (!f) return;
    char buf[128] = {0};
    if (std::fgets(buf, sizeof(buf), f)) {
        trimTail(buf);
        char* colon = std::strchr(buf, ':');
        int port = kDefaultPort;
        if (colon) {
            *colon = '\0';
            trimTail(buf);
            int p = std::atoi(colon + 1);
            if (p > 0 && p < 65536) port = p;
        }
        if (buf[0]) {
            std::snprintf(g.host, sizeof(g.host), "%s", buf);
            g.port = port;
        }
    }
    std::fclose(f);
}

int loadToken(bool force) {
    if (g.have_token && !force) return static_cast<int>(std::strlen(g.token));
    FILE* f = std::fopen(kTokenPath, "rb");
    if (!f) { g.have_token = false; return 0; }
    char buf[160] = {0};
    if (!std::fgets(buf, sizeof(buf), f)) { std::fclose(f); g.have_token = false; return 0; }
    std::fclose(f);
    trimTail(buf);
    size_t n = std::strlen(buf);
    if (n < 16) { g.have_token = false; return 0; }
    std::memcpy(g.token, buf, n + 1);
    g.have_token = true;
    return static_cast<int>(n);
}

uint64_t fileSize(const char* path) {
    FILE* f = std::fopen(path, "rb");
    if (!f) return 0;
    std::fseek(f, 0, SEEK_END);
    long sz = std::ftell(f);
    std::fclose(f);
    return sz > 0 ? static_cast<uint64_t>(sz) : 0;
}

uint64_t loadOffset() {
    FILE* f = std::fopen(kOffsetPath, "rb");
    if (!f) return 0;
    char buf[32] = {0};
    if (!std::fgets(buf, sizeof(buf), f)) { std::fclose(f); return 0; }
    std::fclose(f);
    return std::strtoull(buf, nullptr, 10);
}

void saveOffset(uint64_t off) {
    FILE* f = std::fopen(kOffsetPath, "wb");
    if (!f) return;
    std::fprintf(f, "%llu\n", static_cast<unsigned long long>(off));
    std::fclose(f);
}

void loadState() {
    g.cfg_ver = -1;
    g.bank_ver[0] = '\0';
    g.ota_ver[0] = '\0';
    g.menu_ota_ver[0] = '\0';
    FILE* f = std::fopen(kStatePath, "rb");
    if (!f) return;
    char line[160];
    while (std::fgets(line, sizeof(line), f)) {
        trimTail(line);
        if (std::strncmp(line, "config_version=", 15) == 0)
            g.cfg_ver = std::atoi(line + 15);
        else if (std::strncmp(line, "bank_version=", 13) == 0)
            std::snprintf(g.bank_ver, sizeof(g.bank_ver), "%.95s", line + 13);
        else if (std::strncmp(line, "ota_version=", 12) == 0)
            std::snprintf(g.ota_ver, sizeof(g.ota_ver), "%.63s", line + 12);
        else if (std::strncmp(line, "menu_ota_version=", 17) == 0)
            std::snprintf(g.menu_ota_ver, sizeof(g.menu_ota_ver), "%.63s", line + 17);
    }
    std::fclose(f);
}

void saveState() {
    FILE* f = std::fopen(kStateTmp, "wb");
    if (!f) return;
    bool ok = std::fprintf(f, "config_version=%d\nbank_version=%s\nota_version=%s\nmenu_ota_version=%s\n",
                           g.cfg_ver, g.bank_ver, g.ota_ver, g.menu_ota_ver) > 0;
    if (std::fclose(f) != 0 || !ok) { std::remove(kStateTmp); return; }
    std::remove(kStatePath);
    if (std::rename(kStateTmp, kStatePath) != 0) {
        std::remove(kStateTmp);
        syncLog("save sync_state failed");
    }
}

/* ---------------- tiny HTTP client on bsd sockets ---------------- */

bool initNet(); // defined with the worker below

// Set by the menu UI thread when the console enters/leaves system sleep.
// While set, the worker performs no socket/nifm I/O (see syncSetAsleep).
std::atomic<bool> g_systemAsleep{false};

int tcpOpen() {
    if (!g.sock_ok) return -1;
    int fd = -1;
    for (int attempt = 1; attempt <= 4; ++attempt) {
        fd = socket(AF_INET, SOCK_STREAM, 0);
        if (fd >= 0) break;
        // Theme Shop tears down its HTTP runtime on failure; if bsd was exited
        // underneath us, re-initialize before giving up on this heartbeat.
        if (attempt == 2) {
            g.sock_ok = false;
            initNet();
        }
        svcSleepThread(120000000ULL);
    }
    if (fd < 0) return -1;

    sockaddr_in sa;
    std::memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons(static_cast<uint16_t>(g.port));
    if (inet_pton(AF_INET, g.host, &sa.sin_addr) != 1) { close(fd); return -2; }

    timeval tv{};
    tv.tv_sec = 4;
    tv.tv_usec = 0;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    // Non-blocking connect with a short timeout. A blocking connect() on the
    // Switch bsd stack ignores SO_SNDTIMEO and can hang for minutes when the
    // SYN is silently dropped (wrong gateway / routed subnet), which used to
    // freeze the whole sync worker right after "network services ready".
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    int crc = connect(fd, reinterpret_cast<sockaddr*>(&sa), sizeof(sa));
    if (crc != 0) {
        int ce = errno;
        if (ce != EINPROGRESS && ce != EWOULDBLOCK) {
            close(fd);
            return -(1000 + ce); // connect refused / unreachable immediately
        }
        fd_set wfds;
        FD_ZERO(&wfds);
        FD_SET(fd, &wfds);
        timeval ctv{};
        ctv.tv_sec = 5;
        ctv.tv_usec = 0;
        int sr = select(fd + 1, nullptr, &wfds, nullptr, &ctv);
        if (sr <= 0) {
            close(fd);
            return -1000 - ETIMEDOUT; // no SYN-ACK within 5 s (route blocked)
        }
        int soerr = 0;
        socklen_t elen = sizeof(soerr);
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &elen) != 0 || soerr != 0) {
            if (soerr == 0) soerr = errno;
            close(fd);
            return -(1000 + soerr);
        }
    }
    if (flags >= 0) fcntl(fd, F_SETFL, flags);
    return fd;
}

int sendAll(int fd, const char* buf, size_t len) {
    size_t off = 0;
    while (off < len) {
        ssize_t n = send(fd, buf + off, len - off, 0);
        if (n <= 0) return -1;
        off += static_cast<size_t>(n);
    }
    return 0;
}

int httpPostRaw(const char* path, const char* ctype, const char* body, size_t bodyLen) {
    int fd = tcpOpen();
    if (fd < 0) return fd;
    int hlen = std::snprintf(g.hdr, sizeof(g.hdr),
        "POST %s HTTP/1.1\r\n"
        "Host: %s:%d\r\n"
        "Authorization: Bearer %s\r\n"
        "Content-Type: %s\r\n"
        "Content-Length: %u\r\n"
        "Connection: close\r\n\r\n",
        path, g.host, g.port, g.token, ctype, static_cast<unsigned>(bodyLen));
    if (hlen <= 0 || hlen >= static_cast<int>(sizeof(g.hdr))) { close(fd); return -4; }
    if (sendAll(fd, g.hdr, static_cast<size_t>(hlen)) != 0 ||
        (bodyLen && sendAll(fd, body, bodyLen) != 0)) { close(fd); return -5; }
    ssize_t got = recv(fd, g.resp, sizeof(g.resp) - 1, 0);
    close(fd);
    if (got <= 0) return -6;
    g.resp[got] = '\0';
    if (std::strncmp(g.resp, "HTTP/1.1 2", 10) == 0 || std::strncmp(g.resp, "HTTP/1.0 2", 10) == 0)
        return 0;
    const char* sp = std::strchr(g.resp, ' ');
    int code = sp ? std::atoi(sp + 1) : 0;
    return code > 0 ? code : -6;
}

int httpPostJson(const char* path, const char* body, size_t bodyLen) {
    return httpPostRaw(path, "application/json", body, bodyLen);
}

bool ciPrefix(const char* s, const char* lit, size_t n) {
    for (size_t i = 0; i < n; ++i) {
        char a = s[i];
        char b = lit[i];
        if (a >= 'A' && a <= 'Z') a = static_cast<char>(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = static_cast<char>(b - 'A' + 'a');
        if (a != b) return false;
    }
    return true;
}

bool headerStr(const char* headers, const char* name, char* out, size_t cap) {
    size_t nl = std::strlen(name);
    const char* p = headers;
    while (*p) {
        const char* eol = std::strstr(p, "\r\n");
        if (!eol) break;
        if (static_cast<size_t>(eol - p) > nl + 1 && ciPrefix(p, name, nl) && p[nl] == ':') {
            const char* v = p + nl + 1;
            while (v < eol && (*v == ' ' || *v == '\t')) ++v;
            size_t len = static_cast<size_t>(eol - v);
            if (len >= cap) len = cap - 1;
            std::memcpy(out, v, len);
            out[len] = '\0';
            return true;
        }
        p = eol + 2;
    }
    return false;
}

int headerInt(const char* headers, const char* name, int def) {
    char buf[32];
    if (!headerStr(headers, name, buf, sizeof(buf))) return def;
    return std::atoi(buf);
}

const char* jsonFind(const char* json, const char* key) {
    char pat[64];
    int n = std::snprintf(pat, sizeof(pat), "\"%s\"", key);
    if (n <= 0 || n >= static_cast<int>(sizeof(pat))) return nullptr;
    const char* p = std::strstr(json, pat);
    if (!p) return nullptr;
    p += n;
    while (*p == ' ' || *p == '\t') ++p;
    if (*p != ':') return nullptr;
    ++p;
    while (*p == ' ' || *p == '\t') ++p;
    return p;
}

int jsonGetLong(const char* json, const char* key, int def) {
    const char* p = jsonFind(json, key);
    if (!p) return def;
    char* end = nullptr;
    long v = std::strtol(p, &end, 10);
    return (end == p) ? def : static_cast<int>(v);
}

bool jsonGetStr(const char* json, const char* key, char* out, size_t cap) {
    const char* p = jsonFind(json, key);
    if (!p || *p != '"') return false;
    ++p;
    size_t j = 0;
    while (*p && *p != '"' && j + 1 < cap) {
        if (*p == '\\' && p[1]) ++p;
        out[j++] = *p++;
    }
    out[j] = '\0';
    return *p == '"';
}

int httpGetSmall(const char* path, char* out, size_t cap) {
    int fd = tcpOpen();
    if (fd < 0) return fd;
    int hlen = std::snprintf(g.hdr, sizeof(g.hdr),
        "GET %s HTTP/1.1\r\n"
        "Host: %s:%d\r\n"
        "Authorization: Bearer %s\r\n"
        "Connection: close\r\n\r\n",
        path, g.host, g.port, g.token);
    if (hlen <= 0 || hlen >= static_cast<int>(sizeof(g.hdr))) { close(fd); return -4; }
    if (sendAll(fd, g.hdr, static_cast<size_t>(hlen)) != 0) { close(fd); return -5; }

    size_t total = 0;
    while (total + 1 < sizeof(g.resp)) {
        ssize_t n = recv(fd, g.resp + total, sizeof(g.resp) - 1 - total, 0);
        if (n <= 0) break;
        total += static_cast<size_t>(n);
        g.resp[total] = '\0';
        char* sep = std::strstr(g.resp, "\r\n\r\n");
        if (sep && std::strchr(sep + 4, '}')) break;
    }
    close(fd);
    if (total == 0) return -6;
    if (std::strncmp(g.resp, "HTTP/1.1 2", 10) != 0 && std::strncmp(g.resp, "HTTP/1.0 2", 10) != 0) {
        const char* sp = std::strchr(g.resp, ' ');
        int code = sp ? std::atoi(sp + 1) : 0;
        return code > 0 ? code : -6;
    }
    char* body = std::strstr(g.resp, "\r\n\r\n");
    if (!body) return -7;
    body += 4;
    std::snprintf(out, cap, "%s", body);
    return 0;
}

/// GET a raw file into tmpPath (streamed). Captures X-Mathlock-* headers in g.
/// Returns 0 on success, positive HTTP status, negative transport/format error.
int httpGetToFile(const char* path, const char* tmpPath, uint64_t maxBytes) {
    g.hdr_cfg_ver = -1;
    g.hdr_bank_ver[0] = '\0';
    g.hdr_ota_ver[0] = '\0';
    g.hdr_menu_ota_ver[0] = '\0';

    int fd = tcpOpen();
    if (fd < 0) return fd;
    int hlen = std::snprintf(g.hdr, sizeof(g.hdr),
        "GET %s HTTP/1.1\r\n"
        "Host: %s:%d\r\n"
        "Authorization: Bearer %s\r\n"
        "Connection: close\r\n\r\n",
        path, g.host, g.port, g.token);
    if (hlen <= 0 || hlen >= static_cast<int>(sizeof(g.hdr))) { close(fd); return -4; }
    if (sendAll(fd, g.hdr, static_cast<size_t>(hlen)) != 0) { close(fd); return -5; }

    size_t total = 0;
    for (;;) {
        if (total + 1 >= sizeof(g.hdr)) { close(fd); return -7; }
        ssize_t n = recv(fd, g.hdr + total, sizeof(g.hdr) - 1 - total, 0);
        if (n <= 0) { close(fd); return -6; }
        total += static_cast<size_t>(n);
        g.hdr[total] = '\0';
        if (std::strstr(g.hdr, "\r\n\r\n")) break;
    }
    char* sep = std::strstr(g.hdr, "\r\n\r\n");
    if (!sep) { close(fd); return -7; }
    if (std::strncmp(g.hdr, "HTTP/1.1 2", 10) != 0 && std::strncmp(g.hdr, "HTTP/1.0 2", 10) != 0) {
        const char* sp = std::strchr(g.hdr, ' ');
        int code = sp ? std::atoi(sp + 1) : 0;
        close(fd);
        return code > 0 ? code : -6;
    }

    char hdrCopy[1024];
    size_t hlen2 = static_cast<size_t>(sep - g.hdr);
    if (hlen2 > sizeof(hdrCopy) - 3) hlen2 = sizeof(hdrCopy) - 3;
    std::memcpy(hdrCopy, g.hdr, hlen2);
    hdrCopy[hlen2] = '\r';
    hdrCopy[hlen2 + 1] = '\n';
    hdrCopy[hlen2 + 2] = '\0';

    char te[32] = "";
    if (headerStr(hdrCopy, "Transfer-Encoding", te, sizeof(te)) && te[0]) {
        close(fd);
        return -8;
    }
    g.hdr_cfg_ver = headerInt(hdrCopy, "X-Mathlock-Config-Version", -1);
    headerStr(hdrCopy, "X-Mathlock-Bank-Version", g.hdr_bank_ver, sizeof(g.hdr_bank_ver));
    headerStr(hdrCopy, "X-Mathlock-Ota-Version", g.hdr_ota_ver, sizeof(g.hdr_ota_ver));
    headerStr(hdrCopy, "X-Mathlock-Menu-Ota-Version", g.hdr_menu_ota_ver, sizeof(g.hdr_menu_ota_ver));
    int declaredLen = headerInt(hdrCopy, "Content-Length", -1);

    size_t bodyFirst = total - static_cast<size_t>(sep - g.hdr) - 4;
    const char* first = sep + 4;
    if (bodyFirst > maxBytes) { close(fd); return -12; }

    FILE* f = std::fopen(tmpPath, "wb");
    if (!f) { close(fd); return -9; }
    size_t written = 0;
    int rc = 0;
    if (bodyFirst) {
        if (std::fwrite(first, 1, bodyFirst, f) != bodyFirst) rc = -10;
        written = bodyFirst;
    }
    while (rc == 0) {
        ssize_t n = recv(fd, g.dl, sizeof(g.dl), 0);
        if (n < 0) { rc = -11; break; }
        if (n == 0) break;
        if (written + static_cast<size_t>(n) > maxBytes) { rc = -12; break; }
        if (std::fwrite(g.dl, 1, static_cast<size_t>(n), f) != static_cast<size_t>(n)) { rc = -10; break; }
        written += static_cast<size_t>(n);
    }
    close(fd);
    if (std::fclose(f) != 0 && rc == 0) rc = -10;
    if (rc == 0 && declaredLen >= 0 && written != static_cast<size_t>(declaredLen)) rc = -13;
    if (rc != 0) std::remove(tmpPath);
    return rc;
}

int replaceFile(const char* tmp, const char* dst) {
    std::remove(dst);
    if (std::rename(tmp, dst) == 0) return 0;
    std::remove(tmp);
    return -1;
}

/* ---------------- downlink: config.ini / bank / menu OTA ---------------- */

void writeNote(const char* text) {
    FILE* f = std::fopen(kNotePath, "wb");
    if (!f) return;
    std::fputs(text, f);
    std::fclose(f);
}

int applyMenuOta(const char* ver) {
    if (!ver || !ver[0] || std::strlen(ver) >= sizeof(g.menu_ota_ver)) return -30;
    int rc = httpGetToFile("/api/v1/device/menu/ota/file", kMenuTmpPath, kMaxMenuOta);
    if (rc != 0) {
        std::remove(kMenuTmpPath);
        return rc < 0 ? rc : -rc;
    }
    if (std::strcmp(g.hdr_menu_ota_ver, ver) != 0) {
        std::remove(kMenuTmpPath);
        return -31;
    }
    uint64_t sz = fileSize(kMenuTmpPath);
    if (sz < kMenuOtaFloor || sz > kMaxMenuOta) {
        std::remove(kMenuTmpPath);
        return -32;
    }
    {
        FILE* f = std::fopen(kMenuTmpPath, "rb");
        if (!f) { std::remove(kMenuTmpPath); return -33; }
        char magic[4] = {0};
        bool nso = (std::fread(magic, 1, 4, f) == 4 && std::memcmp(magic, "NSO0", 4) == 0);
        std::fclose(f);
        if (!nso) { std::remove(kMenuTmpPath); return -34; }
    }

    // main.prev <- main, main <- main.ota. Abort (keep old main) on any failure.
    std::remove(kMenuPrevPath);
    if (std::rename(kMenuPath, kMenuPrevPath) != 0) {
        std::remove(kMenuTmpPath);
        return -35;
    }
    if (std::rename(kMenuTmpPath, kMenuPath) != 0) {
        std::rename(kMenuPrevPath, kMenuPath); // rollback
        std::remove(kMenuTmpPath);
        return -36;
    }
    std::snprintf(g.menu_ota_ver, sizeof(g.menu_ota_ver), "%s", ver);
    saveState();
    writeNote("菜单新版本已下载，重启 Switch 后生效");
    syncLog("menu ota applied: %s (%llu bytes); old menu kept as main.prev, reboot to load",
            ver, static_cast<unsigned long long>(sz));
    return 1;
}

int downlinkSync() {
    int rc = httpGetSmall("/api/v1/device/meta", g.meta, sizeof(g.meta));
    if (rc != 0) return rc < 0 ? rc : -rc;

    int srvCfg = jsonGetLong(g.meta, "config_version", -1);
    char srvBank[96] = "";
    if (srvCfg < 0 || !jsonGetStr(g.meta, "bank_version", srvBank, sizeof(srvBank)) || !srvBank[0]) {
        syncLog("dl: meta parse failed cfg=%d bank=%s", srvCfg, srvBank);
        return -20;
    }
    char srvOta[64] = "";
    if (!jsonGetStr(g.meta, "menu_ota_version", srvOta, sizeof(srvOta))) srvOta[0] = '\0';

    bool needCfg  = (srvCfg != g.cfg_ver);
    bool needBank = (std::strcmp(srvBank, g.bank_ver) != 0);
    bool needOta  = (srvOta[0] && std::strcmp(srvOta, g.menu_ota_ver) != 0);
    if (!needCfg && !needBank && !needOta) return 0;
    syncLog("dl: need cfg=%d bank=%d menu_ota=%d (srv cfg=%d bank=%s ota=%s)",
            needCfg ? 1 : 0, needBank ? 1 : 0, needOta ? 1 : 0, srvCfg, srvBank, srvOta);

    if (needCfg) {
        rc = httpGetToFile("/api/v1/device/file?name=config.ini", kCfgTmp, kMaxSmallFile);
        if (rc != 0) {
            std::remove(kCfgTmp);
            syncLog("dl: config.ini GET failed rc=%d", rc < 0 ? rc : -rc);
            return rc < 0 ? rc : -rc;
        }
        if (g.hdr_cfg_ver != srvCfg) {
            std::remove(kCfgTmp);
            syncLog("dl: config.ini version mismatch hdr=%d srv=%d", g.hdr_cfg_ver, srvCfg);
            return -22;
        }
    }
    if (needBank) {
        rc = httpGetToFile("/api/v1/device/file?name=questions.txt", kTxtTmp, kMaxSmallFile);
        if (rc != 0) {
            std::remove(kCfgTmp);
            std::remove(kTxtTmp);
            syncLog("dl: questions.txt GET failed rc=%d", rc < 0 ? rc : -rc);
            return rc < 0 ? rc : -rc;
        }
        char tb[96] = "";
        std::snprintf(tb, sizeof(tb), "%s", g.hdr_bank_ver);
        rc = httpGetToFile("/api/v1/device/file?name=questions.idx", kIdxTmp, kMaxSmallFile);
        if (rc != 0) {
            std::remove(kCfgTmp);
            std::remove(kTxtTmp);
            std::remove(kIdxTmp);
            syncLog("dl: questions.idx GET failed rc=%d", rc < 0 ? rc : -rc);
            return rc < 0 ? rc : -rc;
        }
        if (std::strcmp(tb, srvBank) != 0 || std::strcmp(g.hdr_bank_ver, srvBank) != 0) {
            std::remove(kCfgTmp);
            std::remove(kTxtTmp);
            std::remove(kIdxTmp);
            return -22;
        }
    }

    if (needCfg) {
        if (replaceFile(kCfgTmp, kCfgPath) != 0) {
            std::remove(kTxtTmp);
            std::remove(kIdxTmp);
            return -23;
        }
        g.cfg_ver = srvCfg;
        saveState();
    }
    if (needBank) {
        if (replaceFile(kTxtTmp, kTxtPath) != 0) {
            std::remove(kIdxTmp);
            return -24;
        }
        if (replaceFile(kIdxTmp, kIdxPath) != 0) return -25;
        std::snprintf(g.bank_ver, sizeof(g.bank_ver), "%s", srvBank);
        saveState();
    }
    if (needOta) {
        int orc = applyMenuOta(srvOta);
        if (orc < 0) {
            syncLog("menu ota failed ver=%s rc=%d; old menu kept", srvOta, orc);
            return orc;
        }
    }
    syncLog("downlink synced: cfg_v=%d bank_v=%s menu_ota_v=%s", g.cfg_ver, g.bank_ver, g.menu_ota_ver);
    return 1;
}

/* ---------------- uplink: heartbeat / ledger / log ---------------- */

void localIp(char* out, size_t cap) {
    out[0] = '\0';
    if (!g.nifm_ok) return;
    u32 ip = 0, mask = 0, gw = 0, dns1 = 0, dns2 = 0;
    if (R_SUCCEEDED(nifmGetCurrentIpConfigInfo(&ip, &mask, &gw, &dns1, &dns2)) && ip)
        std::snprintf(out, cap, "%u.%u.%u.%u", ip & 0xff, (ip >> 8) & 0xff,
                      (ip >> 16) & 0xff, (ip >> 24) & 0xff);
}

int sendHeartbeat() {
    char ip[32];
    char body[256];
    localIp(ip, sizeof(ip));
    int n = std::snprintf(body, sizeof(body),
        "{\"device_id\":\"switch-emummc\",\"client\":\"%s\",\"local_ip\":\"%s\"}",
        kClientName, ip);
    if (n <= 0 || n >= static_cast<int>(sizeof(body))) return -4;
    return httpPostJson("/api/v1/device/heartbeat", body, static_cast<size_t>(n));
}

int drainLedger() {
    int sentAny = 0;
    for (int batch = 0; batch < 6; ++batch) {
        uint64_t total = fileSize(kLedgerPath);
        if (g.ledger_off > total) {
            g.ledger_off = 0;
            saveOffset(0);
        }
        if (total <= g.ledger_off) break;

        FILE* f = std::fopen(kLedgerPath, "rb");
        if (!f) break;
        if (std::fseek(f, static_cast<long>(g.ledger_off), SEEK_SET) != 0) { std::fclose(f); break; }

        size_t pos = static_cast<size_t>(std::snprintf(g.body, sizeof(g.body),
            "{\"device_id\":\"switch-emummc\",\"events\":["));
        if (pos + 8 >= sizeof(g.body)) { std::fclose(f); break; }

        int count = 0;
        uint64_t batchEnd = g.ledger_off;
        uint64_t skippedTo = g.ledger_off;
        bool dropped = false;
        while (std::fgets(g.line, sizeof(g.line), f)) {
            size_t llen = std::strlen(g.line);
            if (llen == 0) continue;
            bool complete = (g.line[llen - 1] == '\n');
            long after = std::ftell(f);
            if (!complete) {
                if (std::feof(f)) break; // partial line still being appended
                int ch;
                while ((ch = std::fgetc(f)) != EOF && ch != '\n') {}
                skippedTo = static_cast<uint64_t>(std::ftell(f));
                dropped = true;
                continue;
            }
            if (g.line[0] != '{') {
                skippedTo = static_cast<uint64_t>(after);
                dropped = true;
                continue;
            }
            while (llen && (g.line[llen - 1] == '\n' || g.line[llen - 1] == '\r'))
                g.line[--llen] = '\0';
            if (llen < 2) {
                skippedTo = static_cast<uint64_t>(after);
                dropped = true;
                continue;
            }
            if (count >= kMaxEvents || pos + llen + 4 >= sizeof(g.body)) break;
            if (count > 0) g.body[pos++] = ',';
            std::memcpy(g.body + pos, g.line, llen);
            pos += llen;
            ++count;
            batchEnd = static_cast<uint64_t>(after);
        }
        std::fclose(f);

        if (count == 0) {
            if (dropped) {
                g.ledger_off = skippedTo;
                saveOffset(g.ledger_off);
                continue;
            }
            break;
        }
        std::memcpy(g.body + pos, "]}", 3);
        pos += 2;

        int rc = httpPostJson("/api/v1/device/ledger", g.body, pos);
        if (rc != 0) {
            if (batch == 0) syncLog("ledger upload failed rc=%d (will retry)", rc);
            break;
        }
        g.ledger_off = batchEnd;
        saveOffset(g.ledger_off);
        syncLog("ledger synced %d event(s), offset %llu", count,
                static_cast<unsigned long long>(g.ledger_off));
        sentAny = 1;
    }
    return sentAny;
}

struct LogSource {
    const char* path;
    const char* name;
    uint64_t lastSize = 0;
};

// Logs pushed to the NAS so the parent/AI can debug without pulling the SD
// card. Each source lands as its own named file on the NAS (LOG_DIR/<name>.log),
// readable via GET /api/v1/device/log?name=<name>. Only the tail (last kLogTail
// bytes) is sent, and only when the file grew since the previous upload; a
// shrunk file (log rotation) resets lastSize to 0 and re-sends on the next tick.
LogSource g_logs[] = {
    { kLogPath,       "switchu-sync",   0 },
    { kTracePath,     "switchu-boot",   0 },
    { kMenuLogPath,   "switchu-menu",   0 },
    { kDaemonLogPath, "switchu-daemon", 0 },
};

int uploadLogIfChanged(uint32_t tick) {
    if (tick < g.log_retry_tick) return 0;
    int uploaded = 0;
    for (auto& src : g_logs) {
        uint64_t sz = fileSize(src.path);
        if (sz == 0 || sz == src.lastSize) continue;
        size_t want = sz > kLogTail ? kLogTail : static_cast<size_t>(sz);
        FILE* f = std::fopen(src.path, "rb");
        if (!f) continue;
        if (std::fseek(f, static_cast<long>(sz - want), SEEK_SET) != 0) { std::fclose(f); continue; }
        size_t n = std::fread(g.body, 1, want, f);
        std::fclose(f);
        if (n == 0) continue;
        char q[96];
        std::snprintf(q, sizeof(q), "/api/v1/device/log?name=%s", src.name);
        int rc = httpPostRaw(q, "text/plain; charset=utf-8", g.body, n);
        if (rc == 0) {
            src.lastSize = sz;
            uploaded = 1;
        } else {
            g.log_retry_tick = tick + kLogRetrySec;
            break; // NAS unreachable: stop, retry after the backoff window
        }
    }
    return uploaded;
}

// Atmosphere creport writes <timestamp>_<program_id>.log to this directory.
// When the menu crashes its sync worker dies with it, so the newest report is
// uploaded on the next boot; no SD card pull is needed to diagnose the crash.
static char s_crashBuf[65536];

void uploadCrashReportIfAny(uint32_t tick) {
    if (tick % 10 != 0) return;
    DIR* d = opendir(kCrashDir);
    if (!d) return;
    char best[128] = {0};
    struct dirent* e = nullptr;
    while ((e = readdir(d)) != nullptr) {
        const char* n = e->d_name;
        size_t len = std::strlen(n);
        if (len < 5 || len >= sizeof(best)) continue;
        if (std::strcmp(n + len - 4, ".log") != 0) continue;
        if (best[0] == 0 || std::strcmp(n, best) > 0) std::strcpy(best, n);
    }
    closedir(d);
    if (best[0] == 0 || std::strcmp(best, g.last_crash_name) == 0) return;
    char path[256];
    std::snprintf(path, sizeof(path), "%s/%s", kCrashDir, best);
    uint64_t sz = fileSize(path);
    if (sz == 0) return;
    FILE* f = std::fopen(path, "rb");
    if (!f) return;
    size_t n = 0;
    if (sz <= sizeof(s_crashBuf)) {
        n = std::fread(s_crashBuf, 1, static_cast<size_t>(sz), f);
    } else {
        // Keep both the header (exception type / PC) and the tail (module list).
        size_t head = sizeof(s_crashBuf) / 2;
        size_t tail = sizeof(s_crashBuf) - head;
        n = std::fread(s_crashBuf, 1, head, f);
        if (std::fseek(f, static_cast<long>(sz - tail), SEEK_SET) == 0)
            n += std::fread(s_crashBuf + n, 1, tail, f);
    }
    std::fclose(f);
    if (n == 0) return;
    int rc = httpPostRaw("/api/v1/device/log?name=switchu-crash", "text/plain; charset=utf-8",
                         s_crashBuf, n);
    if (rc == 0) {
        std::strncpy(g.last_crash_name, best, sizeof(g.last_crash_name) - 1);
        g.last_crash_name[sizeof(g.last_crash_name) - 1] = '\0';
        syncLog("crash report uploaded: %s (%llu bytes, sent %zu)", best,
                static_cast<unsigned long long>(sz), n);
    }
}

// FileLog rotates menu.log / daemon.log to <tag>-<timestamp>.log on every
// launch, so the log from just before a crash/sleep hang is sitting in an
// archive once the menu restarts. Upload the 2 newest archives per tag so the
// previous session's tail is always readable remotely without pulling the SD.
char s_uploadedArchives[8][128] = {};
int  s_uploadedArchiveCount = 0;

bool wasArchiveUploaded(const char* name) {
    for (int i = 0; i < s_uploadedArchiveCount; ++i)
        if (std::strcmp(s_uploadedArchives[i], name) == 0) return true;
    return false;
}

void markArchiveUploaded(const char* name) {
    if (s_uploadedArchiveCount >= 8) {
        std::memmove(s_uploadedArchives, s_uploadedArchives + 1,
                     sizeof(s_uploadedArchives) - sizeof(s_uploadedArchives[0]));
        --s_uploadedArchiveCount;
    }
    std::strncpy(s_uploadedArchives[s_uploadedArchiveCount], name, 127);
    s_uploadedArchives[s_uploadedArchiveCount][127] = '\0';
    ++s_uploadedArchiveCount;
}

void uploadArchivedLogs(uint32_t tick) {
    if (tick % 10 != 0) return;
    DIR* d = opendir("/sdmc/config/SwitchU");
    if (!d) d = opendir("sdmc:/config/SwitchU");
    if (!d) return;
    char found[8][128] = {};
    int n = 0;
    struct dirent* e = nullptr;
    while ((e = readdir(d)) != nullptr && n < 8) {
        const char* nm = e->d_name;
        bool isMenu = std::strncmp(nm, "menu-", 5) == 0;
        bool isDaemon = std::strncmp(nm, "daemon-", 7) == 0;
        if (!isMenu && !isDaemon) continue;
        size_t len = std::strlen(nm);
        if (len < 12 || len >= sizeof(found[0])) continue;
        if (std::strcmp(nm + len - 4, ".log") != 0) continue;
        std::strcpy(found[n++], nm);
    }
    closedir(d);
    for (int i = 0; i < n; ++i)
        for (int j = i + 1; j < n; ++j)
            if (std::strcmp(found[j], found[i]) > 0) {
                char tmp[128];
                std::strcpy(tmp, found[i]);
                std::strcpy(found[i], found[j]);
                std::strcpy(found[j], tmp);
            }
    int menuCnt = 0, daemonCnt = 0;
    for (int i = 0; i < n && (menuCnt < 2 || daemonCnt < 2); ++i) {
        const bool isMenu = found[i][0] == 'm';
        if (isMenu ? menuCnt >= 2 : daemonCnt >= 2) continue;
        const int idx = isMenu ? ++menuCnt : ++daemonCnt;
        if (wasArchiveUploaded(found[i])) continue;
        char path[256];
        std::snprintf(path, sizeof(path), "sdmc:/config/SwitchU/%s", found[i]);
        uint64_t sz = fileSize(path);
        if (sz == 0) continue;
        FILE* f = std::fopen(path, "rb");
        if (!f) continue;
        size_t want = sz > sizeof(g.body) ? sizeof(g.body) : static_cast<size_t>(sz);
        if (std::fseek(f, static_cast<long>(sz - want), SEEK_SET) != 0) { std::fclose(f); continue; }
        size_t got = std::fread(g.body, 1, want, f);
        std::fclose(f);
        if (got == 0) continue;
        char q[128];
        std::snprintf(q, sizeof(q), "/api/v1/device/log?name=%s-prev%d",
                      isMenu ? "switchu-menu" : "switchu-daemon", idx);
        if (httpPostRaw(q, "text/plain; charset=utf-8", g.body, got) == 0)
            markArchiveUploaded(found[i]);
    }
}

/* ---------------- worker thread ---------------- */

// Same init path the Theme Shop already uses inside this applet
// (nifm user service + socketInitializeDefault). Both libnx service guards
// return LibnxError_AlreadyInitialized (0xF59 = MAKERESULT(345, 7)) when
// another component in this process already owns the runtime; in that case
// the sockets/nifm are usable and treating it as a failure kept the sync
// worker permanently stuck before its first heartbeat.
constexpr Result kLibnxAlreadyInitialized = MAKERESULT(345, 7);
bool initNet() {
    if (!g.nifm_ok) {
        Result nrc = nifmInitialize(NifmServiceType_User);
        g.init_nrc = nrc;
        g.nifm_ok = R_SUCCEEDED(nrc) || nrc == kLibnxAlreadyInitialized;
    }
    if (g.sock_ok) return true;
    Result src = socketInitializeDefault();
    g.init_src = src;
    g.sock_ok = R_SUCCEEDED(src) || src == kLibnxAlreadyInitialized;
    return g.sock_ok;
}

void logLocalNet() {
    if (!g.nifm_ok) return;
    u32 ip = 0, mask = 0, gw = 0, dns1 = 0, dns2 = 0;
    if (R_SUCCEEDED(nifmGetCurrentIpConfigInfo(&ip, &mask, &gw, &dns1, &dns2)))
        syncLog("local net ip=%u.%u.%u.%u gw=%u.%u.%u.%u mask=%u.%u.%u.%u",
                ip & 0xff, (ip >> 8) & 0xff, (ip >> 16) & 0xff, (ip >> 24) & 0xff,
                gw & 0xff, (gw >> 8) & 0xff, (gw >> 16) & 0xff, (gw >> 24) & 0xff,
                mask & 0xff, (mask >> 8) & 0xff, (mask >> 16) & 0xff, (mask >> 24) & 0xff);
}

// Bring up a saved Wi-Fi profile without sending the user to system settings.
// Stock qlaunch asks nifm for a network on boot; our menu has to do it itself.
// We request the "Local" confirmation option so the console only joins the LAN
// and never runs Nintendo's internet connection test.
void requestSavedWifi() {
    if (!g.nifm_ok) return;
    u32 ip = 0;
    if (R_SUCCEEDED(nifmGetCurrentIpAddress(&ip)) && ip != 0) {
        syncLog("wifi already up ip=%u.%u.%u.%u", ip & 0xff, (ip >> 8) & 0xff,
                (ip >> 16) & 0xff, (ip >> 24) & 0xff);
        return;
    }
    // The libnx pinned by CI predates nifmEnumerateNetworkProfiles, so just
    // create a default request (preset 0x2): nifm itself picks the best saved
    // profile and brings the link up.
    NifmRequest req;
    Result rc = nifmCreateRequest(&req, true);
    syncLog("nifm request create rc=0x%08x", static_cast<unsigned>(rc));
    if (R_FAILED(rc)) return;
    // IRequest cmd 11 = SetConnectionConfirmationOption; 2 = NotRequired:
    // join the saved LAN profile without running Nintendo's conntest.
    u8 localOnly = 2;
    serviceAssumeDomain(&req.s);
    Result orc = serviceDispatchIn(&req.s, 11, localOnly);
    if (R_FAILED(orc))
        syncLog("nifm request local-only opt rc=0x%08x", static_cast<unsigned>(orc));
    // Never let a submitted request survive system sleep: an active nifm
    // request left behind on sleep/wake can hang the console on wake.
    Result krc = nifmRequestSetKeptInSleep(&req, false);
    if (R_FAILED(krc))
        syncLog("nifm request kept-in-sleep rc=0x%08x", static_cast<unsigned>(krc));
    rc = nifmRequestSubmit(&req);
    syncLog("nifm request submit rc=0x%08x", static_cast<unsigned>(rc));
    if (R_SUCCEEDED(rc)) {
        bool up = false;
        for (int i = 0; i < 75; ++i) { // at most 15 s
            if (g_systemAsleep.load()) {
                syncLog("nifm request aborted: console sleeping");
                break;
            }
            svcSleepThread(200000000ULL);
            u32 cur = 0;
            if (R_SUCCEEDED(nifmGetCurrentIpAddress(&cur)) && cur != 0) {
                up = true;
                syncLog("nifm request link up ip=%u.%u.%u.%u after=%dms",
                        cur & 0xff, (cur >> 8) & 0xff, (cur >> 16) & 0xff, (cur >> 24) & 0xff,
                        (i + 1) * 200);
                break;
            }
            NifmRequestState st = NifmRequestState_Invalid;
            nifmGetRequestState(&req, &st);
            if (st != NifmRequestState_OnHold && st != NifmRequestState_Unknown1) {
                Result rr = nifmGetResult(&req);
                syncLog("nifm request done state=%d result=0x%08x after=%dms",
                        static_cast<int>(st), static_cast<unsigned>(rr), (i + 1) * 200);
                break;
            }
            if (i == 74)
                syncLog("nifm request still pending after 15s");
        }
        // Always cancel before close: nifmRequestClose() only drops our
        // handles, it does not withdraw a submitted request.
        Result crc = nifmRequestCancel(&req);
        syncLog("nifm request cancel rc=0x%08x link_up=%d", static_cast<unsigned>(crc), up ? 1 : 0);
    }
    nifmRequestClose(&req);
}

void workerMain() {
    // Let the applet / network stack settle after the menu appears.
    for (int i = 0; i < 3; ++i) svcSleepThread(1000000000ULL);

    // Keep sync.log bounded: rotate once it grows past 128 KiB.
    if (fileSize(kLogPath) > kLogMax) std::remove(kLogPath);

    initNet();
    if (g.nifm_ok) requestSavedWifi();
    if (!g.sock_ok && initNet())
        syncLog("network services ready");
    loadServer();
    loadToken(true);
    loadState();
    g.ledger_off = loadOffset();
    syncLog("worker started (nifm=0x%08x socket=0x%08x nas=%s:%d token=%d ledger_off=%llu "
            "cfg_v=%d bank=%s menu_ota=%s)",
            static_cast<unsigned>(g.init_nrc), static_cast<unsigned>(g.init_src),
            g.host, g.port, g.have_token ? 1 : 0,
            static_cast<unsigned long long>(g.ledger_off), g.cfg_ver, g.bank_ver, g.menu_ota_ver);
    logLocalNet();

    uint32_t tick = 0;
    uint32_t nextHb = 0, nextDl = 0, nextNetRetry = 0;
    bool onlineKnown = false, lastOnline = false;
    int dlFails = 0;
    bool tokenWarned = false;

    for (;;) {
        // No socket/nifm I/O while the console is asleep: network work in
        // flight across the sleep boundary has hung wake on hardware.
        if (!g_systemAsleep.load()) {
        if (!g.sock_ok) {
            if (tick == 0 || tick >= nextNetRetry) {
                if (initNet()) {
                    syncLog("network services ready");
                    logLocalNet();
                } else {
                    nextNetRetry = tick + 15;
                    if (tick == 0) syncLog("network init failed nifm=0x%08x socket=0x%08x",
                                           static_cast<unsigned>(g.init_nrc),
                                           static_cast<unsigned>(g.init_src));
                }
            }
        } else {
            if (tick % 30 == 0) {
                loadToken(true);
                loadServer();
            }
            int tlen = loadToken(false);
            if (tlen <= 0) {
                if (!tokenWarned) {
                    tokenWarned = true;
                    syncLog("device_token.txt missing or too short; sync paused");
                }
            } else {
                tokenWarned = false;
                if (tick >= nextHb) {
                    int rc = sendHeartbeat();
                    nextHb = tick + kHeartbeatSec;
                    if (rc == 0) {
                        if (!onlineKnown || !lastOnline)
                            syncLog("heartbeat ok, NAS %s:%d reachable", g.host, g.port);
                        onlineKnown = true;
                        lastOnline = true;
                        if (tick >= nextDl) {
                            int drc = downlinkSync();
                            if (drc < 0) {
                                if (++dlFails < 3) nextDl = tick + 2;
                                else { nextDl = tick + kMetaSec; dlFails = 0; }
                                if (dlFails <= 1) syncLog("downlink failed rc=%d; will retry", drc);
                            } else {
                                nextDl = tick + kMetaSec;
                                dlFails = 0;
                            }
                        }
                    } else {
                        if (!onlineKnown || lastOnline)
                            syncLog("heartbeat failed rc=%d, NAS %s:%d unreachable", rc, g.host, g.port);
                        onlineKnown = true;
                        lastOnline = false;
                        nextHb = tick + kOfflineRetry;
                    }
                }
                drainLedger();
                uploadLogIfChanged(tick);
                uploadCrashReportIfAny(tick);
                uploadArchivedLogs(tick);
            }
        }
        } // !g_systemAsleep
        for (int i = 0; i < 10; ++i) svcSleepThread(100000000ULL);
        ++tick;
    }
}

} // namespace

namespace {
Thread g_workerThread{};
// libnx threadCreate() validates that a caller-provided stack is 0x1000-aligned
// (otherwise LibnxError_BadInput -> 0x1759) and that its size is page-aligned.
alignas(0x1000) u8 g_workerStack[0x20000]; // 128 KiB static stack (no heap / pthread alloc)

void workerEntry(void*) {
    try {
        workerMain();
    } catch (...) {
        syncLog("worker terminated by exception");
    }
}
} // namespace

// features.ini [features] sync=0 turns the whole sync worker off. Missing file
// or missing key means enabled. Checked every time syncEnsureStarted() is
// called so the feature can be enabled later without restarting the menu.
bool syncFeatureEnabled() {
    FILE* f = std::fopen("sdmc:/config/mathlock/features.ini", "rb");
    if (!f) return true;
    char buf[512];
    const size_t n = std::fread(buf, 1, sizeof(buf) - 1, f);
    std::fclose(f);
    buf[n] = '\0';
    const char* p = std::strstr(buf, "sync");
    if (!p) return true;
    p += 4;
    while (*p == ' ' || *p == '\t') ++p;
    if (*p != '=') return true;
    ++p;
    while (*p == ' ' || *p == '\t') ++p;
    return !(*p == '0' || *p == 'f' || *p == 'F' || *p == 'n' || *p == 'N');
}

void syncSetAsleep(bool asleep) {
    // Called from the menu UI thread on the sleep/wake edge. No logging here:
    // syncLog is the worker's file writer and the sleep path must stay light.
    g_systemAsleep.store(asleep);
}

void syncEnsureStarted() {
    if (g_started) return;
    if (!syncFeatureEnabled()) return;
    g_started = true;
    // libnx threadCreate instead of std::thread: no heap allocation for the
    // stack, no exception path, and a failure is reported without touching
    // the rest of the menu.
    Result rc = threadCreate(&g_workerThread, workerEntry, nullptr, g_workerStack,
                             sizeof(g_workerStack), 0x2C, -2);
    if (R_FAILED(rc)) {
        g_started = false;
        syncLog("threadCreate failed rc=0x%08x", static_cast<unsigned>(rc));
        return;
    }
    rc = threadStart(&g_workerThread);
    if (R_FAILED(rc)) {
        threadClose(&g_workerThread);
        g_started = false;
        syncLog("threadStart failed rc=0x%08x", static_cast<unsigned>(rc));
    }
}

} // namespace switchu::mathlock
