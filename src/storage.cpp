#include "dym.h"
#include <LittleFS.h>

// Outbox = append-only JSONL. Sent records are skipped via s_sendOfs; the file is
// deleted when fully sent and compacted when the sent prefix outweighs the rest.
static SemaphoreHandle_t s_mtx;
static size_t   s_sendOfs = 0;
static uint32_t s_gen = 0;           // bumps whenever offsets become invalid
volatile uint32_t g_outboxCount = 0;

struct Lock {
  Lock()  { xSemaphoreTake(s_mtx, portMAX_DELAY); }
  ~Lock() { xSemaphoreGive(s_mtx); }
};

static bool readLine(File& f, String& out, size_t maxLen) {
  out = "";
  int c;
  bool any = false;
  while ((c = f.read()) >= 0) {
    any = true;
    if (c == '\n') return true;
    if (out.length() < maxLen) out += (char)c;
  }
  return any;
}

static size_t fileSize(const char* path) {
  if (!LittleFS.exists(path)) return 0;
  File f = LittleFS.open(path, "r");
  size_t s = f ? f.size() : 0;
  f.close();
  return s;
}

static void ensureTrailingNewline(const char* path) {
  size_t sz = fileSize(path);
  if (!sz) return;
  File f = LittleFS.open(path, "r");
  f.seek(sz - 1);
  int c = f.read();
  f.close();
  if (c != '\n') { File a = LittleFS.open(path, "a"); a.print('\n'); a.close(); }
}

// lock held
static void compactFrom(size_t pos) {
  s_gen++;
  size_t sz = fileSize(OUTBOX_PATH);
  if (pos >= sz) {
    LittleFS.remove(OUTBOX_PATH);
    s_sendOfs = 0; g_outboxCount = 0;
    return;
  }
  File src = LittleFS.open(OUTBOX_PATH, "r");
  File dst = LittleFS.open(OUTBOX_TMP_PATH, "w");
  if (!src || !dst) { src.close(); dst.close(); return; }
  src.seek(pos);
  uint8_t buf[512];
  uint32_t lines = 0;
  int r;
  while ((r = src.read(buf, sizeof buf)) > 0) {
    for (int i = 0; i < r; i++) if (buf[i] == '\n') lines++;
    dst.write(buf, r);
  }
  src.close(); dst.close();
  LittleFS.remove(OUTBOX_PATH);
  LittleFS.rename(OUTBOX_TMP_PATH, OUTBOX_PATH);
  s_sendOfs = 0;
  g_outboxCount = lines;
}

bool storageBegin() {
  s_mtx = xSemaphoreCreateMutex();
  if (!LittleFS.begin(true)) { Serial.println("[fs] LittleFS mount FAILED"); return false; }
  LittleFS.remove(OUTBOX_TMP_PATH);
  ensureTrailingNewline(LOG_PATH);
  ensureTrailingNewline(OUTBOX_PATH);
  if (LittleFS.exists(OUTBOX_PATH)) {
    File f = LittleFS.open(OUTBOX_PATH, "r");
    uint8_t buf[512]; int r; uint32_t n = 0;
    while ((r = f.read(buf, sizeof buf)) > 0) for (int i = 0; i < r; i++) if (buf[i] == '\n') n++;
    f.close();
    g_outboxCount = n;
  }
  Serial.printf("[fs] LittleFS %u/%u bytes used, outbox=%u records\n",
                (unsigned)LittleFS.usedBytes(), (unsigned)LittleFS.totalBytes(), (unsigned)g_outboxCount);
  return true;
}

// Rejected records (server 400 on a single record) are kept in the log, never resent.
void storageLogRejected(const String& record, const String& error) {
  String e = error;
  e.replace("\\", "/");
  e.replace("\"", "'");
  e.replace("\n", " ");
  Lock l;
  File lf = LittleFS.open(LOG_PATH, "a");
  if (!lf) return;
  lf.print("{\"rejected\":true,\"error\":\"");
  lf.print(e);
  lf.print("\",\"record\":");
  lf.print(record);
  lf.print("}\n");
  lf.close();
}

void storageAppendRecord(const String& line) {
  Lock l;
  // log (rotated)
  File lf = LittleFS.open(LOG_PATH, "a");
  if (lf && lf.size() >= LOG_MAX_BYTES) {
    lf.close();
    LittleFS.remove(LOG_OLD_PATH);
    LittleFS.rename(LOG_PATH, LOG_OLD_PATH);
    lf = LittleFS.open(LOG_PATH, "a");
  }
  if (lf) { lf.print(line); lf.print('\n'); lf.close(); }
  else Serial.println("[fs] log append failed");

  // outbox
  File of = LittleFS.open(OUTBOX_PATH, "a");
  if (!of) { Serial.println("[fs] outbox append failed"); return; }
  of.print(line); of.print('\n');
  size_t sz = of.size();
  of.close();
  g_outboxCount++;
  if (sz > OUTBOX_MAX_BYTES) {   // drop oldest 25% of the unsent part
    File f = LittleFS.open(OUTBOX_PATH, "r");
    f.seek(s_sendOfs + OUTBOX_MAX_BYTES / 4);
    String skip;
    readLine(f, skip, 8);
    size_t pos = f.position();
    f.close();
    compactFrom(pos);
    Serial.printf("[outbox] full, dropped oldest records (still in log), %u left\n", (unsigned)g_outboxCount);
  }
}

int outboxReadBatch(String* lines, int maxN, OutboxCursor& cur) {
  Lock l;
  cur = {s_gen, s_sendOfs, 0, 0};
  if (!LittleFS.exists(OUTBOX_PATH)) return 0;
  File f = LittleFS.open(OUTBOX_PATH, "r");
  if (!f) return 0;
  f.seek(s_sendOfs);
  String line;
  line.reserve(600);
  while (cur.n < maxN && readLine(f, line, OUTBOX_MAX_LINE)) {
    cur.next = f.position();
    line.trim();
    if (line.length() < 2 || line[0] != '{' || line[line.length() - 1] != '}' ||
        line.length() >= OUTBOX_MAX_LINE) { cur.skipped++; continue; }   // corrupt line
    lines[cur.n++] = line;
  }
  f.close();
  return cur.n;
}

void outboxAck(const OutboxCursor& cur) {
  Lock l;
  if (cur.gen != s_gen) return;          // outbox changed meanwhile; server dedups resends
  s_sendOfs = cur.next;
  uint32_t dec = cur.n + cur.skipped;
  g_outboxCount = g_outboxCount > dec ? g_outboxCount - dec : 0;
  size_t sz = fileSize(OUTBOX_PATH);
  if (s_sendOfs >= sz) compactFrom(s_sendOfs);   // all sent -> delete
  else if (s_sendOfs >= OUTBOX_COMPACT_BYTES && s_sendOfs >= sz - s_sendOfs) compactFrom(s_sendOfs);
}

void storageClear() {
  Lock l;
  LittleFS.remove(LOG_PATH);
  LittleFS.remove(LOG_OLD_PATH);
  LittleFS.remove(OUTBOX_PATH);
  LittleFS.remove(OUTBOX_TMP_PATH);
  s_sendOfs = 0; g_outboxCount = 0; s_gen++;
}

void storageDump(Stream& out) {
  const char* files[] = {LOG_OLD_PATH, LOG_PATH};
  uint8_t buf[256];
  Lock l;
  for (const char* p : files) {
    if (!LittleFS.exists(p)) continue;
    File f = LittleFS.open(p, "r");
    int r;
    while ((r = f.read(buf, sizeof buf)) > 0) out.write(buf, r);
    f.close();
  }
}

size_t fsUsed()  { return LittleFS.usedBytes(); }
size_t fsTotal() { return LittleFS.totalBytes(); }
