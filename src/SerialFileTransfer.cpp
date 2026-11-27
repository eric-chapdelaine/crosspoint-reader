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
constexpr size_t MAX_NAME_BYTES = 128;

// .bss, not the loop task's stack: the reader runs with a few KB of stack.
uint8_t chunk[CHUNK_BYTES];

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

String booksPath(const String& name) { return String(BOOKS_DIR) + "/" + name; }

void listBooks() {
  reply("LIST_BEGIN");
  HalFile dir = Storage.open(BOOKS_DIR);
  if (dir && dir.isDirectory()) {
    HalFile entry = dir.openNextFile();
    char name[250];
    while (entry) {
      entry.getName(name, sizeof(name));
      if (!entry.isDirectory() && name[0] != '\0' && name[0] != '.') {
        reply("%s\t%zu", name, entry.size());
      }
      entry.close();
      resetTaskWatchdogIfSubscribed();
      entry = dir.openNextFile();
    }
  }
  dir.close();
  reply("LIST_END");
}

// Replaces an existing file rather than refusing the name: a docked sync should
// be idempotent, and the device cannot usefully hold two copies anyway.
void putFile(long size, const String& name) {
  if (!FsHelpers::isSafePathComponent(name) || name.length() > MAX_NAME_BYTES) {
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

void deleteFile(const String& name) {
  if (!FsHelpers::isSafePathComponent(name) || name.length() > MAX_NAME_BYTES) {
    reply("ERR unsafe name");
    return;
  }
  const String path = booksPath(name);
  if (!Storage.exists(path.c_str())) {
    reply("ERR not found");
    return;
  }
  if (!Storage.remove(path.c_str())) {
    reply("ERR remove failed");
    return;
  }
  reply("OK %s", name.c_str());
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
    deleteFile(cmd.substring(4));
    return true;
  }
  return false;
}

// isPlugged() is the IDF's timer-based USB SOF check: true when a host has
// enumerated us. A dumb charger does not enumerate, so this stays false there.
bool hostAttached() { return HWCDC::isPlugged(); }

}  // namespace serial_transfer
