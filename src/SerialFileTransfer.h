#pragma once

#include <Arduino.h>

// File transfer over the USB-Serial-JTAG port.
//
// The ESP32-C3 has no USB device controller, so the reader can never present
// itself as a USB drive the way the X4 Pro (ESP32-S3) does. The CDC port is the
// only data path over the cable, and it is a good one: it already carries logs,
// screenshots and flashing.
//
// Protocol: one ASCII command line in, one or more ASCII lines out. Binary
// payloads follow the command line as raw bytes, never framed.
//
// Names are relative paths under /Books: "book.epub", or
// "course/lesson.epub" for a file in a subfolder. Uploading into a missing
// folder creates it.
//
//   CMD:PING                        -> PONG
//   CMD:LIST                        -> LIST_BEGIN / <path>\t<size> / LIST_END
//   CMD:PUT <bytes> <path>          -> READY <path>, then ACK <stored> per
//                                      chunk, then OK <path> <bytes> <crc32>
//                                      | ERR <reason>
//   CMD:DEL <path>                  -> OK <path> | ERR <reason>
//   CMD:MKDIR <path>                -> OK <path> | ERR <reason>
//   CMD:RMDIR <path>                -> OK <path> | ERR <reason> (empty dirs only)
//
// A host holding the port open keeps the device awake (see hostAttached), so a
// docked reader can be topped up at any time instead of only on the plug-in
// edge.
namespace serial_transfer {

// Consumes one command (the "CMD:" prefix already stripped and trimmed).
// Returns true when the command belonged to this module.
bool handleCommand(const String& cmd);

// True while a host has the CDC port open. Cheap enough for the main loop.
bool hostAttached();

}  // namespace serial_transfer
