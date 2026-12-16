/*
 * termica - the agent run ledger on disk (IP-306). See agent_ledger.h.
 *
 * Entries are kept in memory (the last AGENT_LEDGER_MEMORY_MAX) and, unless
 * `terminal.agent_ledger = false`, appended to agent-ledger.jsonl in the
 * config folder by a writer thread: lines collect in a 16 KiB buffer that is
 * written at most once a second, when it fills, and at exit. At 4 MiB the
 * file becomes agent-ledger.1.jsonl (one old file kept). The files are read
 * the first time the ledger is searched; a line that does not parse is
 * skipped. All calls belong to the UI thread.
 *
 * Strict C23.
 */
#ifndef TERMICA_AGENT_LEDGER_STORE_H
#define TERMICA_AGENT_LEDGER_STORE_H

#include "agent_ledger.h"

#include <stdbool.h>
#include <stddef.h>

#define AGENT_LEDGER_BUFFER_BYTES  (16u * 1024u)
#define AGENT_LEDGER_FLUSH_MS      1000u

typedef struct AgentLedgerStore AgentLedgerStore;

/* `directory` is the config folder; nullptr keeps everything in memory.
 * nullptr when out of memory. */
AgentLedgerStore *agent_ledger_store_open(const char *directory);

/* Writes what is buffered and stops the writer. */
void agent_ledger_store_close(AgentLedgerStore *store);

/* Records an entry (an entry with the same id is replaced in memory and
 * written again). `on_disk` false keeps it in memory only. */
void agent_ledger_store_add(AgentLedgerStore *store, const AgentLedgerEntry *e, bool on_disk);

/* Writes what is buffered now. */
void agent_ledger_store_flush(AgentLedgerStore *store);

/* The ledger to search, with the files read in on the first call. */
AgentLedger *agent_ledger_store_ledger(AgentLedgerStore *store);

/* File helpers, exposed for the self test. Appends `data` to `path` and,
 * once the file reaches `rotate_bytes`, renames it to `old_path` (replacing
 * it). False when the file could not be written. */
bool agent_ledger_append_file(const char *path, const char *old_path, const char *data,
                              size_t length, size_t rotate_bytes);
/* Adds the entries of `old_path` then `path` to `ledger`; returns the lines
 * skipped. Missing files are fine. */
int agent_ledger_read_files(AgentLedger *ledger, const char *path, const char *old_path);

int agent_ledger_store_selftest(void);

#endif /* TERMICA_AGENT_LEDGER_STORE_H */
