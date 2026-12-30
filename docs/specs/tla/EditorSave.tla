---------------------------- MODULE EditorSave ----------------------------
(* One Text Editor tab and its file: edits, the user's saves, autosave, draft checkpoints, another program that
   changes or deletes the file, and closing with unsaved edits.
   Models: apps/editor/src/session.cpp write (queues behind a running checkpoint or write; applies the save
           transforms, which may add an edit; WriteStarted), its completion (modified = rev != sequence,
           ConflictResolved or WriteDone, a queued save restarts against the version just written, the done
           callback, a checkpoint when still modified), flush (one draft checkpoint, never beside a write; runs a
           queued save), autosaveEvent/wantsAutosave/autosaveFired, prompting, requestClose/ask/afterWrite (an
           answer waits for the write in flight), discard, close, drain/erase, saveChosen, setSettings;
           apps/editor/src/autosave.cpp step (the transition table, copied in Step);
           apps/editor/src/storage.cpp save (the expected version is checked as the file is replaced: a changed or
           deleted file fails) and saveAs (creates or replaces what is there);
           apps/editor/src/editor.cpp conflict ("Replace file" writes over the version the user compared);
           apps/editor/src/session.cpp look/take (no look while a write runs or is queued): a tab without unsaved
           edits reads a changed file again, one with edits or a deleted file raises the conflict, without a write.
   A version is a number from 1; 0 stands for none. disk.by says who wrote it, disk.rev which edit of the tab.
   Guard = "Shipped": the code. Guard = "NoRevCheck": a finished write marks the tab saved even when the user
   typed during it (must fail). *)
EXTENDS Naturals

CONSTANTS Guard, MaxEdits, MaxVersion

None == "None"
NoWrite == [rev |-> 0, prior |-> 0, ow |-> FALSE, cl |-> FALSE]
NoSave == [on |-> FALSE, prior |-> 0, ow |-> FALSE, cl |-> FALSE, trim |-> FALSE]

VARIABLES seq,          \* the buffer's edit count (tab->sequence)
          persisted,    \* the edit the draft checkpoint holds
          written,      \* the edit the tab last wrote to its file
          disk,         \* [ver, by: "Tab" | "Other" | "Gone", rev]
          orig,         \* tab->original: the version the tab last read or wrote
          modified,
          io,           \* tab->saving: None | "Flush" | "Write"
          w,            \* the write in flight: [rev, prior, ow: replace whatever is there, cl: close when saved]
          frev,         \* the edit the checkpoint in flight holds
          pending,      \* tab->pending, a queued save (on = FALSE: none)
          auto,         \* tab->autosave
          setting,      \* the autosave setting
          asking,       \* the "Save changes?" sheet is open (prompts = 1)
          answer,       \* the user's answer, waiting for the write in flight: None | "Save" | "Discard"
          closePending, discarded, erased,
          conflict,     \* tab->conflictPath is set
          external,     \* tab->external: the version found on disk at the conflict, 0 when it was deleted
          approved,     \* versions the user chose to replace
          clobbered     \* a write replaced another program's version the user never chose to replace

vars == <<seq, persisted, written, disk, orig, modified, io, w, frev, pending, auto, setting, asking, answer,
          closePending, discarded, erased, conflict, external, approved, clobbered>>

\* wantsAutosave for a saveable file outside --wait.
El(m, ask, cp, d, s) == s /\ ~ask /\ m /\ ~cp /\ ~d

\* autosave.cpp step; an event a state does not list keeps the state.
Step(from, ev, el) ==
  IF ev = "Close" THEN "Idle"
  ELSE CASE from = "Idle" ->
              IF ev = "ExternalChange" THEN "Conflict"
              ELSE IF ev = "Edit" THEN (IF el THEN "Armed" ELSE "Idle")
              ELSE IF ev = "WriteStarted" THEN "Writing"
              ELSE IF ev = "SettingOff" THEN "Idle" ELSE from
         [] from = "Armed" ->
              IF ev = "ExternalChange" THEN "Conflict"
              ELSE IF ev = "Edit" THEN (IF el THEN "Armed" ELSE "Idle")
              ELSE IF ev = "TimerFired" THEN (IF el THEN "Writing" ELSE "Idle")
              ELSE IF ev = "WriteStarted" THEN "Writing"
              ELSE IF ev = "SettingOff" THEN "Idle" ELSE from
         [] from = "Writing" ->
              IF ev = "WriteDone" THEN (IF el THEN "Armed" ELSE "Idle")
              ELSE IF ev = "WriteFailed" THEN "Failed"
              ELSE IF ev = "ExternalChange" THEN "Conflict" ELSE from
         [] from = "Conflict" ->
              IF ev = "ConflictResolved" THEN (IF el THEN "Armed" ELSE "Idle") ELSE from
         [] from = "Failed" ->
              IF ev = "ExternalChange" THEN "Conflict"
              ELSE IF ev = "Edit" THEN (IF el THEN "Armed" ELSE "Idle")
              ELSE IF ev = "WriteStarted" THEN "Writing"
              ELSE IF ev = "SettingOff" THEN "Idle" ELSE from

\* The save transforms change the buffer (one more edit) or leave it.
Trims(trim) == IF trim /\ seq < MaxEdits THEN {0, 1} ELSE {0}

\* Session::write on a tab that is not discarded. With I/O running (`busy`) it is queued: a queued save keeps the
\* newest target, and closes or transforms if either asked. Else it starts from autosave state `a0`.
StartWrite(busy, a0, prior, ow, cl, trim) ==
  IF busy
  THEN /\ pending' = [on |-> TRUE, prior |-> prior, ow |-> ow, cl |-> cl \/ pending.cl, trim |-> trim \/ pending.trim]
       /\ auto' = a0
       /\ UNCHANGED <<seq, modified, io, w, frev>>
  ELSE \E t \in Trims(trim) :
       /\ seq' = seq + t
       /\ modified' = (modified \/ t = 1)
       /\ auto' = IF a0 = "Writing" THEN a0 ELSE Step(a0, "WriteStarted", FALSE)
       /\ io' = "Write"
       /\ w' = [rev |-> seq + t, prior |-> prior, ow |-> ow, cl |-> cl]
       /\ pending' = NoSave
       /\ UNCHANGED frev

\* drain, at the end of close() and of each I/O callback: a closing tab with no I/O leaves at once (a discarded tab
\* takes its draft with it).
Drain == erased' = (erased \/ (closePending' /\ io' = None))

\* close(): mark, stop autosave, checkpoint what is unsaved (`d`: discarded after this step), drain.
CloseNow(d) ==
  /\ closePending' = TRUE
  /\ auto' = "Idle"
  /\ IF io = None /\ modified /\ ~d /\ persisted # seq
     THEN io' = "Flush" /\ frev' = seq
     ELSE UNCHANGED <<io, frev>>
  /\ Drain

Init == /\ seq = 0 /\ persisted = 0 /\ written = 0
        /\ disk = [ver |-> 1, by |-> "Tab", rev |-> 0] /\ orig = 1
        /\ modified = FALSE /\ io = None /\ w = NoWrite /\ frev = 0 /\ pending = NoSave
        /\ auto = "Idle" /\ setting \in BOOLEAN
        /\ asking = FALSE /\ answer = None
        /\ closePending = FALSE /\ discarded = FALSE /\ erased = FALSE
        /\ conflict = FALSE /\ external = 0 /\ approved = {} /\ clobbered = FALSE

\* Typing (the sheet is modal, so not while it is open).
Edit ==
  /\ ~erased /\ ~asking /\ seq < MaxEdits
  /\ seq' = seq + 1
  /\ modified' = TRUE
  /\ auto' = Step(auto, "Edit", El(TRUE, asking, closePending, discarded, setting))
  /\ UNCHANGED <<persisted, written, disk, orig, io, w, frev, pending, setting, asking, answer,
                 closePending, discarded, erased, conflict, external, approved, clobbered>>

\* The draft debounce (or any flush call) starts a checkpoint.
Flush ==
  /\ ~erased /\ io = None /\ ~discarded /\ modified /\ persisted # seq
  /\ io' = "Flush"
  /\ frev' = seq
  /\ UNCHANGED <<seq, persisted, written, disk, orig, modified, w, pending, auto, setting, asking, answer,
                 closePending, discarded, erased, conflict, external, approved, clobbered>>

\* The checkpoint ends; a queued save starts, else a newer edit is checkpointed.
FlushDone ==
  /\ io = "Flush"
  /\ \E ok \in BOOLEAN :
       /\ persisted' = IF ok THEN frev ELSE persisted
       /\ IF pending.on
          THEN /\ StartWrite(FALSE, auto, pending.prior, pending.ow, pending.cl, pending.trim)
               /\ UNCHANGED <<closePending, erased>>
          ELSE /\ closePending' = (closePending /\ (ok \/ discarded))
               /\ io' = IF ok /\ seq # frev /\ ~discarded THEN "Flush" ELSE None
               /\ frev' = seq
               /\ Drain
               /\ UNCHANGED <<seq, modified, w, pending, auto>>
  /\ UNCHANGED <<written, disk, orig, setting, asking, answer, discarded, conflict, external, approved,
                 clobbered>>

\* The autosave timer: the write starts only if autosave still wants the tab.
TimerFired ==
  /\ ~erased /\ auto = "Armed"
  /\ IF El(modified, asking, closePending, discarded, setting)
     THEN StartWrite(io # None, "Writing", orig, FALSE, FALSE, FALSE)
     ELSE /\ auto' = "Idle"
          /\ UNCHANGED <<seq, modified, io, w, frev, pending>>
  /\ UNCHANGED <<persisted, written, disk, orig, setting, asking, answer, closePending, discarded, erased,
                 conflict, external, approved, clobbered>>

\* Ctrl+S.
Save ==
  /\ ~erased /\ ~asking /\ ~discarded
  /\ StartWrite(io # None, auto, orig, FALSE, FALSE, TRUE)
  /\ UNCHANGED <<persisted, written, disk, orig, setting, asking, answer, closePending, discarded, erased,
                 conflict, external, approved, clobbered>>

\* "Replace file" in the conflict sheet: write over the version the user compared.
Replace ==
  /\ ~erased /\ ~asking /\ ~discarded /\ conflict /\ external # 0
  /\ approved' = approved \cup {external}
  /\ StartWrite(io # None, auto, external, FALSE, FALSE, TRUE)
  /\ UNCHANGED <<persisted, written, disk, orig, setting, asking, answer, closePending, discarded, erased,
                 conflict, external, clobbered>>

\* Save as with the file's own name after it was deleted (saveChosen): create it again.
Recreate ==
  /\ ~erased /\ ~asking /\ ~discarded /\ conflict /\ external = 0
  /\ StartWrite(io # None, auto, orig, TRUE, FALSE, TRUE)
  /\ UNCHANGED <<persisted, written, disk, orig, setting, asking, answer, closePending, discarded, erased,
                 conflict, external, approved, clobbered>>

\* The write in flight ends: written, refused because the file changed or vanished, or failed.
WriteDone ==
  /\ io = "Write"
  /\ LET fits == w.ow \/ (disk.by # "Gone" /\ disk.ver = w.prior)
     IN \E outcome \in (IF fits THEN {"Ok", "Failed"} ELSE {"Changed"}) :
       IF outcome = "Ok"
       THEN LET nv   == disk.ver + 1
                mod1 == IF Guard = "NoRevCheck" THEN FALSE ELSE w.rev # seq
                a1   == Step(auto, IF auto = "Conflict" THEN "ConflictResolved" ELSE "WriteDone",
                             El(mod1, asking, closePending, discarded, setting))
            IN \E t \in (IF pending.on THEN Trims(pending.trim) ELSE {0}) :
               LET m2      == mod1 \/ t = 1
                   a2      == IF pending.on /\ a1 # "Writing" THEN Step(a1, "WriteStarted", FALSE) ELSE a1
                   closing == w.cl /\ ~m2
               IN /\ disk' = [ver |-> nv, by |-> "Tab", rev |-> w.rev]
                  /\ clobbered' = (clobbered \/ (disk.by = "Other" /\ ~w.ow /\ disk.ver \notin approved))
                  /\ orig' = nv
                  /\ written' = w.rev
                  /\ persisted' = IF ~mod1 THEN w.rev ELSE persisted
                  /\ conflict' = FALSE
                  /\ external' = 0
                  /\ seq' = seq + t
                  /\ modified' = m2
                  /\ pending' = NoSave
                  /\ closePending' = (closePending \/ closing)
                  /\ auto' = IF closing THEN "Idle" ELSE a2
                  /\ IF pending.on
                     THEN /\ io' = "Write"
                          /\ w' = [rev |-> seq + t, prior |-> nv, ow |-> pending.ow, cl |-> pending.cl]
                          /\ UNCHANGED frev
                     ELSE /\ io' = IF mod1 /\ ~discarded /\ persisted # seq THEN "Flush" ELSE None
                          /\ frev' = seq
                          /\ w' = NoWrite
       ELSE LET changed == outcome = "Changed"
            IN /\ closePending' = FALSE
               /\ conflict' = (conflict \/ changed)
               /\ external' = IF changed THEN (IF disk.by = "Gone" THEN 0 ELSE disk.ver) ELSE external
               /\ auto' = Step(auto, IF changed THEN "ExternalChange" ELSE "WriteFailed",
                               El(modified, asking, FALSE, discarded, setting))
               /\ pending' = NoSave
               /\ io' = IF modified /\ ~discarded /\ persisted # seq THEN "Flush" ELSE None
               /\ frev' = seq
               /\ w' = NoWrite
               /\ UNCHANGED <<seq, persisted, written, disk, orig, modified, clobbered>>
  /\ Drain
  /\ UNCHANGED <<setting, asking, answer, discarded, approved>>

\* Another program writes or deletes the file.
External ==
  /\ disk.ver < MaxVersion
  /\ \E by \in {"Other", "Gone"} :
       /\ ~(by = "Gone" /\ disk.by = "Gone")
       /\ disk' = [ver |-> disk.ver + 1, by |-> by, rev |-> 0]
  /\ UNCHANGED <<seq, persisted, written, orig, modified, io, w, frev, pending, auto, setting, asking, answer,
                 closePending, discarded, erased, conflict, external, approved, clobbered>>

\* The tab looks at its file and finds another program's work there (Session::take). A version it reads again is one
\* the user sees, so a later save may replace it.
Follow ==
  /\ ~erased /\ ~closePending /\ ~discarded /\ io # "Write" /\ ~pending.on /\ disk.by # "Tab" /\ disk.ver # orig
  /\ IF disk.by = "Other" /\ ~modified
     THEN /\ orig' = disk.ver
          /\ approved' = approved \cup {disk.ver}
          /\ conflict' = FALSE
          /\ external' = 0
          /\ auto' = IF conflict THEN Step(auto, "ConflictResolved", FALSE) ELSE auto
     ELSE /\ conflict' = TRUE
          /\ external' = IF disk.by = "Gone" THEN 0 ELSE disk.ver
          /\ auto' = Step(auto, "ExternalChange", FALSE)
          /\ UNCHANGED <<orig, approved>>
  /\ UNCHANGED <<seq, persisted, written, disk, modified, io, w, frev, pending, setting, asking, answer,
                 closePending, discarded, erased, clobbered>>

\* The autosave setting changes.
Toggle ==
  /\ setting' = ~setting
  /\ auto' = IF setting' THEN (IF modified THEN Step(auto, "Edit", El(modified, asking, closePending, discarded, TRUE))
                               ELSE auto)
             ELSE Step(auto, "SettingOff", FALSE)
  /\ UNCHANGED <<seq, persisted, written, disk, orig, modified, io, w, frev, pending, asking, answer,
                 closePending, discarded, erased, conflict, external, approved, clobbered>>

\* The close button; afterWrite holds it until the write in flight ends.
RequestClose ==
  /\ ~erased /\ ~asking /\ answer = None /\ ~closePending /\ io # "Write"
  /\ IF modified /\ ~discarded
     THEN /\ asking' = TRUE
          /\ auto' = Step(auto, "Edit", FALSE)
          /\ UNCHANGED <<closePending, io, frev, erased>>
     ELSE /\ CloseNow(discarded)
          /\ UNCHANGED asking
  /\ UNCHANGED <<seq, persisted, written, disk, orig, modified, w, pending, setting, answer, discarded,
                 conflict, external, approved, clobbered>>

\* The sheet closes: prompting(false) re-arms autosave; the answer waits for the write in flight.
Answer ==
  /\ asking
  /\ asking' = FALSE
  /\ auto' = IF modified THEN Step(auto, "Edit", El(modified, FALSE, closePending, discarded, setting)) ELSE auto
  /\ answer' \in {None, "Save", "Discard"}
  /\ UNCHANGED <<seq, persisted, written, disk, orig, modified, io, w, frev, pending, setting, closePending,
                 discarded, erased, conflict, external, approved, clobbered>>

Resolve ==
  /\ answer # None /\ io # "Write" /\ ~erased
  /\ answer' = None
  /\ IF answer = "Discard"
     THEN /\ discarded' = TRUE
          /\ pending' = NoSave
          /\ CloseNow(TRUE)
          /\ UNCHANGED <<seq, modified, w>>
     ELSE /\ StartWrite(io # None, auto, orig, FALSE, TRUE, TRUE)
          /\ UNCHANGED <<closePending, discarded, erased>>
  /\ UNCHANGED <<persisted, written, disk, orig, setting, asking, conflict, external, approved, clobbered>>

Next == Edit \/ Flush \/ FlushDone \/ TimerFired \/ Save \/ Replace \/ Recreate \/ WriteDone \/ External \/ Follow
        \/ Toggle \/ RequestClose \/ Answer \/ Resolve

Spec == Init /\ [][Next]_vars

\* Every write and every outside change makes a version: bound them.
VersionBound == disk.ver <= MaxVersion

\* A tab that leaves without "Don't Save" has its last edit in its file or in its draft.
NoLostEdit == erased /\ ~discarded => written = seq \/ persisted = seq
\* "Saved" is true: an unmodified tab's last edit is the one it wrote.
SavedIsTrue == ~modified => written = seq
\* No write replaces another program's version unless the user chose to.
NoClobber == ~clobbered
\* The autosave timer runs only while autosave wants the tab.
ArmedWanted == auto = "Armed" => El(modified, asking, closePending, discarded, setting)
\* Autosave never waits in Writing without a write running or queued.
WritingHasWrite == auto = "Writing" => io = "Write" \/ pending.on
\* "Autosave paused" shows only beside a conflict.
PausedOnConflict == auto = "Conflict" => conflict
=============================================================================
