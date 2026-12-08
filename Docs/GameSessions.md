# Step 3 detached game sessions and play attribution

This document describes the detached launch path added on top of the
`LocalLibrary` play history: how a launch is attributed to a library record,
how the result is persisted before and after the engine runs, and what startup
recovery does and does not cover.

The moving parts are:

| File | Role |
| --- | --- |
| `Sources/GameSession.hpp` | Header-only QtCore supervisor run as the hidden `--run-game-session` helper. Owns the engine as a direct child and writes `status.json`. |
| `Sources/GameSessionReceipt.hpp` | Header-only, versioned attribution receipt (`attribution.json`). QtCore only. |
| `Sources/MainWindow.cpp` | Launcher side: freezes attribution, spawns the helper, polls the status, credits the receipt and reconciles leftovers. |
| `Sources/LocalLibrary.*` | `recordPlayedOnce(sessionId, recordId, elapsedSeconds, finishedAt, error)` stores the session UUID as an idempotency receipt. |

## Launch path

When the output window is disabled, `executeLaunchCommand()` calls
`startDetachedGameSession()`. The launcher:

1. creates a fresh private `QTemporaryDir` named `game-session-XXXXXX` directly
   under the application data directory;
2. freezes one `PlayAttribution` while the launch selection is still current:
   a new session UUID and the record id resolved by `resolvePlayRecordId()`;
3. writes `attribution.json` into the session directory **before** the helper is
   spawned, using `QSaveFile` with the direct-write fallback disabled. If the
   receipt cannot be written, the launch is aborted instead of starting an
   unaccounted game;
4. starts this executable as the hidden helper and polls `status.json`.

Freezing the target before the spawn matters because the selection can change
while a detached game is running; the credit stays tied to what was actually
started.

## Attribution receipt

`attribution.json` is deliberately minimal and versioned:

```json
{
    "schema": 1,
    "sessionId": "<uuid>",
    "recordId": "<uuid>"
}
```

`recordId` is omitted when nothing could be resolved. The receipt never
contains executable paths, arguments, the working directory, environment
variables or any other launch detail: those may contain credentials, and the
receipt is not an instruction to execute anything. Reads are bounded (16 KiB),
reject symlinks, non-regular files and unknown fields, and reject an absent file
rather than treating it as an empty attribution.

## What is credited

`resolvePlayRecordId()` returns a record id only when the launch has exactly one
unambiguous, catalogued content target:

- exactly one distinct effective content file (map packs and non-argument mod
  entries, with DMBs expanded) that is present in the local library; or
- when there are no map packs and no mods at all, the selected IWAD if it is
  catalogued.

Attribution is deliberately disabled in all of these cases:

- **multiple distinct content files** (including the IWAD plus a mod, or two
  mods) - the credit would be ambiguous;
- **an opaque custom argument** - a custom argument entry in the mod list, or a
  non-empty global or preset custom argument string. Such arguments can inject
  extra content files, replace the engine's file list or otherwise change what
  is loaded, so crediting a catalogued file would be a guess;
- **an uncatalogued target** - a single file that the library does not know;
- **no local library** - the library failed to load or was not initialized.

The launcher never imports, relinks or changes a preset to make a launch
attributable.

## Completion

`onDetachedGameSessionTerminal()` receives a terminal status document
(`finished` or `failedToStart`). A session is countable only when
`GameSession` reports `Finished`, `started`, `hasExit`, `countable` and a valid
finish time. For a countable session with a resolved record id, the launcher
calls `LocalLibrary::recordPlayedOnce()` with the receipt's session UUID. The
library stores that UUID, so replaying the same session (in the same process, a
later process or a concurrent writer) never adds the time twice.

If the library write fails, the receipt and the terminal status are **kept**;
the failure is reported through the library error path and the next startup
retries. Nothing is deleted until the play time is durably stored.

A deliberately non-counted session (quick exit, failed start, or a launch with
no single catalogued target) is cleaned up: the exact `status.json` and
`attribution.json` files are removed and the now-empty directory is removed.

## Startup reconciliation

`initLocalLibrary()` calls `reconcileDetachedSessions()` after a successful
library load. This covers a launcher that exited or crashed while a game was
still running, or that failed to write the receipt before closing.

The pass is bounded to 32 `game-session-*` directories per startup and, for each
one, it:

1. requires a real, non-symlinked directory directly under the application data
   directory, owned by the current user with owner-only permissions (Unix);
2. requires a regular, non-symlinked `status.json` no larger than the live
   poller's 1 MiB cap, and a well-formed document with a matching `sessionDir`;
3. skips an absent status (it may be a launch in progress), a `running` status
   (possibly another launcher instance), and malformed or unsafe artifacts;
4. for a terminal status, reads `attribution.json` and applies the same rules as
   the live path: credit exactly once, or clean a deliberately non-counted
   session.

A terminal session whose receipt is missing, unreadable or malformed is left in
place. Deleting it could drop unpaid history, and no broad directory deletion or
recursive removal is ever performed.

## What recovery does not cover

- A session whose `status.json` never reached a terminal state (the helper died,
  the machine lost power before the final write, or the engine is still running)
  is never credited and is not deleted. Only the direct child's terminal status
  is evidence of completion.
- A receipt that cannot be read (corrupt, replaced by a symlink, removed) is left
  alone; the session is not guessed at.
- A permanent library error (for example, a deleted record id or a full receipt
  list) keeps the receipt and terminal status on disk. Reconciliation retries on
  each startup but does not drop the entry.
- Reconciliation only considers directories named `game-session-*` directly
  under the application data directory. It never scans other locations and never
  removes directories recursively.

## Direct-child limitation

The helper supervises only the process it spawns. It does not create a process
group, session or job object, so processes the game forks or launches (helper
daemons, wrapper scripts that detach) survive a stop request and are not
represented in the status document. The recorded exit code is the direct child's
exit code. If a wrapper exits early while its own child keeps running, that early
exit is what is reported and can make the session non-countable.

## Related documentation

- `Docs/LocalLibrary.md` - the store, its receipt list and its dialog.
- `Sources/GameSession.hpp` - status document, helper argv contract and the
  countable-session rules.
