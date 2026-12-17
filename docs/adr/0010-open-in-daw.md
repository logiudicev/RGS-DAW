# ADR 0010: "Open in DAW" from the engine editor

Status: accepted (December 2026)

## Context

The plan has the engine editor talk to the DAW only through the song folder
and a small "open this song" command. The editor knows song folders; the DAW
works on project folders.

## Decisions

- `rgs-daw --open <folder>` takes a project folder, or a song folder the DAW
  exported: its `source/daw-project.txt` names the project. A song made by
  another DAW has no project to open, and the error says so.
- One window: the running DAW listens on a local socket
  (`$XDG_RUNTIME_DIR/rgs-daw.sock`, else `/tmp/rgs-daw-<uid>.sock`, or
  `$RGSDAW_OPEN_SOCKET`). A second `--open` hands its folder over and exits;
  the window comes to the front and opens it. The editor may also connect
  and send `open <folder>\n` itself, and gets `ok` or `error <why>` back.
- Unsaved work is never thrown away by a request: the first one says what
  happened in the status bar; a second request within 3 s opens anyway.
- A socket file left by a crash is replaced. Windows has no socket yet:
  there `--open` opens in a new window.
