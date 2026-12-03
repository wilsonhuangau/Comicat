#pragma once

// OS services for the Rust core (rust/src/host.rs calls the yomi_host_* functions in host.cpp).
// All of their file access goes through iogate (host/io_gate.hpp), closed when quitting.

namespace yomi {

// Where the Rust core's log lines go (default: stderr). level: 0 error, 1 warning, 2 info, 3 debug.
using LogSink = void (*)(int level, const char* msg);
void setLogSink(LogSink sink);

}  // namespace yomi
