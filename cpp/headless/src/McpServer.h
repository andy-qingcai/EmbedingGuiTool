#pragma once

namespace egt::headless {

/// MCP server over stdio: one JSON-RPC 2.0 message per line on stdin, one
/// response per line on stdout (newline-delimited framing, per the MCP stdio
/// transport). Diagnostics go to stderr only; stdin EOF ends the loop cleanly.
///
/// Tools are read-only with respect to devices: `run_autotest` accepts only
/// `sim://` endpoints, `list_plans` only lists `*.json` files, and `version`
/// has no side effects. No flashing, erase, power or real-port tool exists.
int runMcpStdio();

} // namespace egt::headless
