------------------------- MODULE ViewerWordTyping -------------------------
(* One Word file in the Viewer: clicks, letters, undo, saves, and closing, with the helper that holds the document at
   the other end of a pipe.
   Models: apps/viewer/src/word_edit.cpp act/next/ask (a click or key that moves the caret is asked for, and what is
           typed after it waits in `m_acts` until the answer is there; a change goes off at once otherwise) and
           waiting; apps/viewer/src/viewer_window_edit.cpp change (m_changing, and with each answer the depth of the
           document and what it does to the depths known to be in a file) and newStep;
           apps/viewer/src/viewer_window.cpp saveTo (a save waits for a running one and for letters that wait; its
           answer comes in order, the file is put in place on another thread later), unsaved and losesWork;
           apps/viewer/src/viewer_tabs.cpp closeRows (nothing to lose: it closes; else it asks, and Save closes only
           when nothing is unsaved after it);
           andromeda-office/word/src/pen.rs change (a letter after a letter joins its step, unless told not to),
           turn_back.
   A letter is a number, in the order of typing. The document is the sequence of undo steps, each its letters and
   whether it takes more of them (`shut`, `typed` in the code); its content is all letters in a row.
   Guard = "Shipped": the code. "Uncounted": letters that wait don't count as unsaved. "Joins": a letter typed while a
   file is being written joins the step that is in the file. "KeepsDepth": the depth of a file being written isn't
   dropped when undo and a new letter put another state there. Each of these must fail. *)
EXTENDS Naturals, Sequences

CONSTANTS Guard, MaxLetters, MaxClicks, MaxSaves, MaxUndo

None == 99 \* no depth

VARIABLES typed,     \* letters typed so far
          undone,    \* letters Undo took away on purpose
          clicks, saves, undos,
          acts,      \* what waits in the window: 0 a move, n a letter
          moving,    \* the answer to a move is awaited
          pipe,      \* requests to the helper: [k: "Move" | "Letter" | "Undo" | "Save", n, new]
          replies,   \* its answers: [k, depth, gone: letters an undo took away]
          steps,     \* the document: undo steps
          depth, changing, saved, stepEnds,
          saving,    \* "No" | "Asked" | "Placing"
          held,      \* the depth that the file being placed holds, as the window sees it
          part,      \* what is written into the file being placed
          disk,      \* what is in the file
          waitingSave,
          closer,    \* "No" | "Asking" | "Saving" (Save was the answer) | "Closed" | "Discarded"
          thenClose  \* the save in flight closes the tab

vars == <<typed, undone, clicks, saves, undos, acts, moving, pipe, replies, steps, depth, changing, saved, stepEnds,
          saving, held, part, disk, waitingSave, closer, thenClose>>

RECURSIVE Flat(_)
Flat(s) == IF s = <<>> THEN <<>> ELSE Head(s).l \o Flat(Tail(s))
Range(s) == {s[i] : i \in 1..Len(s)}

Waits == \E i \in 1..Len(acts) : acts[i] # 0
Unsaved == changing > 0 \/ (Guard # "Uncounted" /\ Waits) \/ saved # depth
Open == closer \in {"No", "Saving"}

Init == /\ typed = 0 /\ undone = {} /\ clicks = 0 /\ saves = 0 /\ undos = 0
        /\ acts = <<>> /\ moving = FALSE /\ pipe = <<>> /\ replies = <<>> /\ steps = <<>>
        /\ depth = 0 /\ changing = 0 /\ saved = 0 /\ stepEnds = FALSE
        /\ saving = "No" /\ held = None /\ part = <<>> /\ disk = <<>> /\ waitingSave = FALSE
        /\ closer = "No" /\ thenClose = FALSE

\* next(): as much of `q` as can go. Returns the rest, whether a move is awaited, and what goes into the pipe.
RECURSIVE Drain(_, _, _, _, _)
Drain(q, mv, out, ends, ch) ==
  IF mv \/ q = <<>> THEN [q |-> q, mv |-> mv, out |-> out, ends |-> ends, ch |-> ch]
  ELSE IF Head(q) = 0
       THEN Drain(Tail(q), TRUE, Append(out, [k |-> "Move", n |-> 0, new |-> FALSE]), ends, ch)
       ELSE LET new == (Guard # "Joins" /\ ends) \/ (ch = 0 /\ saved = depth)
            IN Drain(Tail(q), FALSE, Append(out, [k |-> "Letter", n |-> Head(q), new |-> new]), FALSE, ch + 1)

Act(a) ==
  LET d == Drain(Append(acts, a), moving, <<>>, stepEnds, changing)
  IN /\ acts' = d.q /\ moving' = d.mv /\ pipe' = pipe \o d.out /\ stepEnds' = d.ends /\ changing' = d.ch

Click == /\ Open /\ clicks < MaxClicks
         /\ clicks' = clicks + 1
         /\ Act(0)
         /\ UNCHANGED <<typed, undone, saves, undos, replies, steps, depth, saved, saving, held, part, disk, waitingSave,
                        closer, thenClose>>

Type == /\ Open /\ typed < MaxLetters
        /\ typed' = typed + 1
        /\ Act(typed + 1)
        /\ UNCHANGED <<undone, clicks, saves, undos, replies, steps, depth, saved, saving, held, part, disk, waitingSave,
                       closer, thenClose>>

Undo == /\ Open /\ undos < MaxUndo
        /\ undos' = undos + 1
        /\ pipe' = Append(pipe, [k |-> "Undo", n |-> 0, new |-> FALSE])
        /\ changing' = changing + 1
        /\ UNCHANGED <<typed, undone, clicks, saves, acts, moving, replies, steps, depth, saved, stepEnds, saving, held,
                       part, disk, waitingSave, closer, thenClose>>

\* The helper takes the next request.
Helper ==
  /\ pipe # <<>>
  /\ pipe' = Tail(pipe)
  /\ LET r == Head(pipe)
         last == Len(steps)
     IN CASE r.k = "Move" ->
               /\ replies' = Append(replies, [k |-> "Move", depth |-> last])
               /\ UNCHANGED <<steps, part, undone>>
          [] r.k = "Letter" ->
               /\ steps' = LET was == IF r.new /\ last > 0 THEN [steps EXCEPT ![last].shut = TRUE] ELSE steps
                           IN IF last > 0 /\ ~was[last].shut THEN [was EXCEPT ![last].l = Append(@, r.n)]
                              ELSE Append(was, [l |-> <<r.n>>, shut |-> FALSE])
               /\ replies' = Append(replies, [k |-> "Change", depth |-> Len(steps')])
               /\ UNCHANGED <<part, undone>>
          [] r.k = "Undo" ->
               /\ steps' = IF last > 0 THEN SubSeq(steps, 1, last - 1) ELSE steps
               /\ undone' = undone \cup (IF last > 0 THEN Range(steps[last].l) ELSE {})
               /\ replies' = Append(replies, [k |-> "Undone", depth |-> Len(steps')])
               /\ UNCHANGED part
          [] r.k = "Save" ->
               /\ part' = Flat(steps)
               /\ replies' = Append(replies, [k |-> "Saved", depth |-> last])
               /\ UNCHANGED <<steps, undone>>
  /\ UNCHANGED <<typed, clicks, saves, undos, acts, moving, depth, changing, saved, stepEnds, saving, held, disk,
                 waitingSave, closer, thenClose>>

Dropped(kept, d) == IF kept # None /\ kept >= d THEN None ELSE kept

\* The window takes the next answer.
Answer ==
  /\ replies # <<>> /\ closer \notin {"Closed", "Discarded"}
  /\ replies' = Tail(replies)
  /\ LET r == Head(replies)
     IN CASE r.k = "Move" ->
               LET d == Drain(acts, FALSE, <<>>, stepEnds, changing)
               IN /\ acts' = d.q /\ moving' = d.mv /\ pipe' = pipe \o d.out /\ stepEnds' = d.ends /\ changing' = d.ch
                  /\ UNCHANGED <<depth, saved, held, saving>>
          [] r.k = "Change" ->
               /\ changing' = changing - 1
               /\ saved' = IF r.depth # depth THEN Dropped(saved, r.depth) ELSE saved
               /\ held' = IF r.depth # depth /\ Guard # "KeepsDepth" THEN Dropped(held, r.depth) ELSE held
               /\ depth' = r.depth
               /\ UNCHANGED <<acts, moving, pipe, stepEnds, saving>>
          [] r.k = "Undone" ->
               /\ changing' = changing - 1
               /\ depth' = r.depth
               /\ UNCHANGED <<acts, moving, pipe, stepEnds, saving, saved, held>>
          [] r.k = "Saved" ->
               /\ saving' = "Placing"
               /\ held' = depth
               /\ UNCHANGED <<acts, moving, pipe, stepEnds, changing, depth, saved>>
  /\ UNCHANGED <<typed, undone, clicks, saves, undos, steps, part, disk, waitingSave, closer, thenClose>>

CanSave == saving = "No" /\ (Guard = "Uncounted" \/ ~Waits)
Ask == /\ saving' = "Asked" /\ stepEnds' = TRUE /\ waitingSave' = FALSE
       /\ pipe' = Append(pipe, [k |-> "Save", n |-> 0, new |-> FALSE])

\* Ctrl+S, or Save as the answer on closing.
Save(close) ==
  IF ~Unsaved
  THEN /\ closer' = IF close THEN "Closed" ELSE closer
       /\ UNCHANGED <<saving, stepEnds, waitingSave, pipe, thenClose>>
  ELSE /\ thenClose' = (thenClose \/ close)
       /\ closer' = IF close THEN "Saving" ELSE closer
       /\ IF CanSave THEN Ask ELSE waitingSave' = TRUE /\ UNCHANGED <<saving, stepEnds, pipe>>

Press == /\ Open /\ saves < MaxSaves /\ saves' = saves + 1 /\ Save(FALSE)
         /\ UNCHANGED <<typed, undone, clicks, undos, acts, moving, replies, steps, depth, changing, saved, held, part, disk>>

\* saveWaiting, when a save is done and when the letters that waited are on their way.
Later == /\ waitingSave /\ CanSave /\ closer \notin {"Closed", "Discarded"}
         /\ IF Unsaved THEN Ask /\ UNCHANGED <<closer, thenClose>>
            ELSE /\ waitingSave' = FALSE /\ thenClose' = FALSE
                 /\ closer' = IF thenClose THEN "Closed" ELSE closer
                 /\ UNCHANGED <<saving, stepEnds, pipe>>
         /\ UNCHANGED <<typed, undone, clicks, saves, undos, acts, moving, replies, steps, depth, changing, saved, held, part,
                        disk>>

\* The file is in place, and the window hears of it.
Placed ==
  /\ saving = "Placing" /\ closer \notin {"Closed", "Discarded"}
  /\ disk' = part /\ saving' = "No" /\ saved' = held /\ held' = None
  /\ LET un == changing > 0 \/ (Guard # "Uncounted" /\ Waits) \/ held # depth
     IN IF thenClose /\ ~waitingSave
        THEN closer' = (IF un THEN "No" ELSE "Closed") /\ thenClose' = FALSE
        ELSE UNCHANGED <<closer, thenClose>>
  /\ UNCHANGED <<typed, undone, clicks, saves, undos, acts, moving, pipe, replies, steps, depth, changing, stepEnds, part,
                 waitingSave>>

\* The cross of the tab.
Close == /\ closer = "No"
         /\ closer' = IF Unsaved THEN "Asking" ELSE "Closed"
         /\ UNCHANGED <<typed, undone, clicks, saves, undos, acts, moving, pipe, replies, steps, depth, changing, saved,
                        stepEnds, saving, held, part, disk, waitingSave, thenClose>>

Choose == /\ closer = "Asking"
          /\ \/ Save(TRUE)
             \/ closer' \in {"No", "Discarded"} /\ UNCHANGED <<saving, stepEnds, waitingSave, pipe, thenClose>>
          /\ UNCHANGED <<typed, undone, clicks, saves, undos, acts, moving, replies, steps, depth, changing, saved, held,
                         part, disk>>

Next == Click \/ Type \/ Undo \/ Helper \/ Answer \/ Press \/ Later \/ Placed \/ Close \/ Choose
Spec == Init /\ [][Next]_vars /\ WF_vars(Helper) /\ WF_vars(Answer) /\ WF_vars(Later) /\ WF_vars(Placed)

\* A tab that closed without "Don't save" has every letter in its file that Undo did not take away.
NothingLost == closer = "Closed" => \A n \in 1..typed : n \in Range(disk) \/ n \in undone
\* When the window says that all is saved, the file is the document.
SavedIsTrue == (~Unsaved /\ pipe = <<>> /\ replies = <<>>) => disk = Flat(steps)
\* Letters stand in the order they were typed.
InOrder == LET all == Flat(steps) IN \A i, j \in 1..Len(all) : i < j => all[i] < all[j]
\* Save on closing comes to an end.
SaveEnds == (closer = "Saving") ~> (closer # "Saving")
=============================================================================
