#pragma once
/* Prints "MEMCPY <caller> <calls> <KiB>" lines for the top callers and resets. */
void memtrace_report(int top);
