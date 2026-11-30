#include "SerialFileTransfer.h"

#include <FsHelpers.h>
#include <HalStorage.h>
#include <Logging.h>
#include <esp_rom_crc.h>

#include <cstdarg>

#include "util/TaskWatchdog.h"

namespace serial_transfer {
namespace {

constexpr const char* BOOKS_DIR = "/Books";
constexpr size_t CHUNK_BYTES = 4096;
constexpr size_t MAX_UPLOAD_BYTES = 8 * 1024 * 1024;
constexpr uint32_t STALL_TIMEOUT_MS = 20000;
// Total length of the relative path, slashes included.
constexpr size_t MAX_NAME_BYTES = 128;
// Bounds for the recursive LIST walk, so a pathological tree cannot hold the
// protocol open long enough for the host to call it hung.
constexpr uint8_t MAX_LIST_DEPTH = 4;
constexpr size_t MAX_LIST_ENTRIES = 500;

// .bss, not the loop task's stack: the reader runs with a few KB of stack.
uint8_t chunk[CHUNK_BYTES];
char entryName[250];

void reply(const char* format, ...) {
  va_list args;
  va_start(args, format);
  logSerial.vprintf(format, args);
  va_end(args);
  logSerial.print('\n');
}

// Reads exactly len bytes, or fewer if the host goes quiet.
//
// The CDC port's RX queue is 256 bytes and the driver drops bytes silently when
// it is full (HWCDC.cpp:226-235), so a host must pace its writes. Bulk read()
// rather than readBytes() keeps the drain as fast as one queue pop per byte.
size_t readExact(uint8_t* dest, size_t len) {
  size_t got = 0;
  uint32_t lastProgress = millis();
  while (got < len) {
    const int n = static_cast<int>(logSerial.read(dest + got, len - got));
    if (n > 0) {
      got += static_cast<size_t>(n);
      lastProgress = millis();
      resetTaskWatchdogIfSubscribed();
      continue;
    }
    if (millis() - lastProgress > STALL_TIMEOUT_MS) {
      break;
    }
  }
  return got;
}

// "<Books>/<relative path>".
String booksPath(const String& rel) { return String(BOOKS_DIR) + "/" + rel; }

// Accepts "<component>(/<component>)*" under /Books. Every component has to pass
// the rule the flat upload used, which is what keeps "." and ".." out, so a
// relative path can only ever address a location inside /Books.
bool isSafeRelativePath(const String& rel) {
  if (rel.isEmpty() || rel.length() > MAX_NAME_BYTES) return false;
  if (rel[0] == '/' || rel.indexOf('\\') >= 0) return false;
  unsigned int from = 0;
  while (true) {
    const int slash = rel.indexOf('/', from);
    const String component = slash < 0 ? rel.substring(from) : rel.substring(from, slash);
    if (!FsHelpers::isSafePathComponent(component)) return false;
    if (slash < 0) return true;
    from = static_cast<unsigned int>(slash) + 1;
  }
}

String parentOf(const String& rel) {
  const int slash = rel.lastIndexOf('/');
  if (slash < 0) return String(BOOKS_DIR);
  return booksPath(rel.substring(0, slash));
}

// mkdir()'s pFlag creates any missing ancestors, so one call covers a nested
// target. An existing parent is left alone.
bool ensureParent(const String& rel) {
  const String parent = parentOf(rel);
  return parent == BOOKS_DIR || Storage.exists(parent.c_str()) || Storage.mkdir(parent.c_str(), true);
}

// Emits "<relative path>\t<size>" for files, descending into subdirectories.
// Names directly in /Books stay bare, so a flat library lists exactly as before.
void listDir(const String& rel, uint8_t depth, size_t& listed) {
  const String path = rel.isEmpty() ? String(BOOKS_DIR) : booksPath(rel);
  HalFile dir = Storage.open(path.c_str());
  if (!dir || !dir.isDirectory()) {
    dir.close();
    return;
  }
  while (listed < MAX_LIST_ENTRIES) {
    resetTaskWatchdogIfSubscribed();
    HalFile entry = dir.openNextFile();
    if (!entry) {
      entry.close();
      break;
    }
    entryName[0] = '\0';
    entry.getName(entryName, sizeof(entryName));
    const bool isDir = entry.isDirectory();
    const size_t size = isDir ? 0 : entry.size();
    entry.close();
    if (entryName[0] == '\0' || entryName[0] == '.') continue;

    const String child = rel.isEmpty() ? String(entryName) : rel + "/" + entryName;
    // Only the reply buffer bounds a listed name. MAX_NAME_BYTES bounds what an
    // upload may name, and existing books can exceed it (copied onto the card),
    // so applying it here would make them look deleted.
    if (child.length() >= sizeof(entryName)) continue;
    if (isDir) {
      if (depth >= MAX_LIST_DEPTH) continue;
      // SdFat's iterator cannot be used while a child directory is open, so
      // resume this one by offset when the walk returns.
      const size_t resume = dir.position();
      dir.close();
      listDir(child, depth + 1, listed);
      dir = Storage.open(path.c_str());
      if (!dir || !dir.isDirectory() || !dir.seekSet(resume)) break;
      continue;
    }
    reply("%s\t%zu", child.c_str(), size);
    ++listed;
  }
  dir.close();
}

void listBooks() {
  reply("LIST_BEGIN");
  size_t listed = 0;
  listDir("", 0, listed);
  reply("LIST_END");
}

// Replaces an existing file rather than refusing the name: a docked sync should
// be idempotent, and the device cannot usefully hold two copies anyway.
void putFile(long size, const String& name) {
  if (!isSafeRelativePath(name)) {
    reply("ERR unsafe name");
    return;
  }
  if (size <= 0 || static_cast<size_t>(size) > MAX_UPLOAD_BYTES) {
    reply("ERR bad size");
    return;
  }
  if (!Storage.exists(BOOKS_DIR) && !Storage.mkdir(BOOKS_DIR)) {
    reply("ERR no %s", BOOKS_DIR);
    return;
  }
  if (!ensureParent(name)) {
    reply("ERR cannot create folder");
    return;
  }

  const String path = booksPath(name);
  HalFile file;
  if (!Storage.openFileForWrite("USB", path, file)) {
    reply("ERR cannot create");
    return;
  }

  // esp_rom_crc32_le already applies the pre/post inversion of standard CRC-32,
  // so a zero seed and no final flip reproduces zlib.crc32() on the host. Getting
  // this wrong makes every transfer look corrupt while the bytes are fine.
  uint32_t crc = 0;
  reply("READY %s", name.c_str());
  size_t remaining = static_cast<size_t>(size);
  while (remaining > 0) {
    const size_t want = remaining < CHUNK_BYTES ? remaining : CHUNK_BYTES;
    const size_t got = readExact(chunk, want);
    if (got != want) {
      file.close();
      Storage.remove(path.c_str());
      reply("ERR short payload %zu/%zu", got, want);
      return;
    }
    if (file.write(chunk, want) != want) {
      file.close();
      Storage.remove(path.c_str());
      reply("ERR sd write failed");
      return;
    }
    crc = esp_rom_crc32_le(crc, chunk, want);
    remaining -= want;
    // Acknowledge each chunk: the host sends the next one only after this, which
    // is what keeps the 256-byte RX queue from overflowing and silently dropping
    // bytes (HWCDC.cpp:226-235).
    reply("ACK %zu", static_cast<size_t>(size) - remaining);
  }
  file.close();
  reply("OK %s %zu %08x", name.c_str(), static_cast<size_t>(size), static_cast<unsigned>(crc));
}

// Removes a file, or an empty directory when the path names one.
void deletePath(const String& rel) {
  if (!isSafeRelativePath(rel)) {
    reply("ERR unsafe name");
    return;
  }
  const String path = booksPath(rel);
  HalFile target = Storage.open(path.c_str());
  if (!target) {
    reply("ERR not found");
    return;
  }
  const bool isDir = target.isDirectory();
  target.close();
  if (!(isDir ? Storage.rmdir(path.c_str()) : Storage.remove(path.c_str()))) {
    reply("ERR remove failed");
    return;
  }
  reply("OK %s", rel.c_str());
}

// mkdir -p semantics: an existing folder is success, so a sync can ask every
// time without tracking what it already made.
void makeDir(const String& rel) {
  if (!isSafeRelativePath(rel)) {
    reply("ERR unsafe name");
    return;
  }
  if (!Storage.exists(BOOKS_DIR) && !Storage.mkdir(BOOKS_DIR)) {
    reply("ERR no %s", BOOKS_DIR);
    return;
  }
  const String path = booksPath(rel);
  HalFile existing = Storage.open(path.c_str());
  if (existing) {
    const bool isDir = existing.isDirectory();
    existing.close();
    if (!isDir) {
      reply("ERR exists as file");
      return;
    }
    reply("OK %s", rel.c_str());
    return;
  }
  if (!Storage.mkdir(path.c_str(), true)) {
    reply("ERR mkdir failed");
    return;
  }
  reply("OK %s", rel.c_str());
}

// Empty directories only: rmdir() refuses anything holding entries, which is
// what keeps a mistyped path from taking books with it.
void removeDir(const String& rel) {
  if (!isSafeRelativePath(rel)) {
    reply("ERR unsafe name");
    return;
  }
  const String path = booksPath(rel);
  HalFile dir = Storage.open(path.c_str());
  if (!dir) {
    reply("ERR not found");
    return;
  }
  const bool isDir = dir.isDirectory();
  dir.close();
  if (!isDir) {
    reply("ERR not a directory");
    return;
  }
  if (!Storage.rmdir(path.c_str())) {
    reply("ERR not empty");
    return;
  }
  reply("OK %s", rel.c_str());
}

}  // namespace

bool handleCommand(const String& cmd) {
  if (cmd == "PING") {
    reply("PONG");
    return true;
  }
  if (cmd == "LIST") {
    listBooks();
    return true;
  }
  if (cmd.startsWith("PUT ")) {
    const String rest = cmd.substring(4);
    const int space = rest.indexOf(' ');
    if (space <= 0) {
      reply("ERR usage: CMD:PUT <bytes> <name>");
      return true;
    }
    putFile(rest.substring(0, space).toInt(), rest.substring(space + 1));
    return true;
  }
  if (cmd.startsWith("DEL ")) {
    deletePath(cmd.substring(4));
    return true;
  }
  if (cmd.startsWith("MKDIR ")) {
    makeDir(cmd.substring(6));
    return true;
  }
  if (cmd.startsWith("RMDIR ")) {
    removeDir(cmd.substring(6));
    return true;
  }
  return false;
}

// isPlugged() is the IDF's timer-based USB SOF check: true when a host has
// enumerated us. A dumb charger does not enumerate, so this stays false there.
bool hostAttached() { return HWCDC::isPlugged(); }

}  // namespace serial_transfer
