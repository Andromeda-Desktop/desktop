---------------------------- MODULE SheetWorker ----------------------------
(* L2: a controller's alive token guards its async work, but the controller outlives the sheet whose nodes it writes.
   Models: apps/files/src/get_info_sheet.cpp (dtor clears m_alive and stops the count worker; updateSize writes m_size),
           apps/files/src/files_window.cpp m_info (replaced on the next Get Info, kept after dismiss),
           apps/files/src/compress_sheet.cpp (same shape),
           andromeda-app-kit/src/app/app_window.cpp presentSheet/dismissSheet (frees the sheet's nodes),
           andromeda-ui/src/core/deferred_call.h callLaterIfAlive (alive checked on the main thread at dispatch),
           BlockingPool worker (checks its stop flag between items: one post can follow a stop request).
   Owner = "Window": the shipped code (must fail). Owner = "Sheet": the sheet owns the controller and releases it
   when it detaches, which clears alive before the nodes die (the fix). *)
EXTENDS Naturals

CONSTANTS Owner, MaxGen

Gens == 1..MaxGen

VARIABLES ctrl,     \* generation of the controller the window holds, 0 = none
          shown,    \* generation whose sheet nodes are live, 0 = none
          alive,    \* alive token per controller generation
          worker,   \* "Idle" | "Running" | "Stopping" per generation
          posts,    \* queued main-thread posts per generation
          crashed

vars == <<ctrl, shown, alive, worker, posts, crashed>>

Init == /\ ctrl = 0 /\ shown = 0
        /\ alive = [g \in Gens |-> FALSE]
        /\ worker = [g \in Gens |-> "Idle"]
        /\ posts = [g \in Gens |-> 0]
        /\ crashed = FALSE

Release(g, w) == IF g = 0 THEN w ELSE [w EXCEPT ![g] = IF @ = "Running" THEN "Stopping" ELSE @]

\* Get Info: a new controller replaces the held one (its dtor clears alive, stops the worker) and presents its sheet.
Present ==
  /\ shown = 0
  /\ ctrl < MaxGen
  /\ LET g == ctrl + 1 IN
       /\ ctrl' = g
       /\ shown' = g
       /\ alive' = [alive EXCEPT ![g] = TRUE, ![ctrl] = IF ctrl = 0 THEN @ ELSE FALSE]
       /\ worker' = [Release(ctrl, worker) EXCEPT ![g] = "Running"]
  /\ UNCHANGED <<posts, crashed>>

\* The user closes the sheet: its nodes die. With Owner = "Sheet" the controller dies with it.
Dismiss ==
  /\ shown # 0
  /\ shown' = 0
  /\ IF Owner = "Sheet"
       THEN /\ alive' = [alive EXCEPT ![ctrl] = FALSE]
            /\ worker' = Release(ctrl, worker)
            /\ ctrl' = 0
       ELSE UNCHANGED <<alive, worker, ctrl>>
  /\ UNCHANGED <<posts, crashed>>

\* Worker thread: posts a size update; a stop request lets the item in hand post once more, then it exits.
Post(g) ==
  /\ worker[g] \in {"Running", "Stopping"}
  /\ posts' = [posts EXCEPT ![g] = @ + 1]
  /\ worker' = IF worker[g] = "Stopping" THEN [worker EXCEPT ![g] = "Idle"] ELSE worker
  /\ UNCHANGED <<ctrl, shown, alive, crashed>>

Finish(g) ==
  /\ worker[g] \in {"Running", "Stopping"}
  /\ worker' = [worker EXCEPT ![g] = "Idle"]
  /\ UNCHANGED <<ctrl, shown, alive, posts, crashed>>

\* Main thread: callLaterIfAlive runs the update only while alive; updateSize writes the sheet's label.
Deliver(g) ==
  /\ posts[g] > 0
  /\ posts' = [posts EXCEPT ![g] = @ - 1]
  /\ crashed' = (alive[g] /\ shown # g)
  /\ UNCHANGED <<ctrl, shown, alive, worker>>

Next == Present \/ Dismiss \/ \E g \in Gens : Post(g) \/ Finish(g) \/ Deliver(g)

Spec == Init /\ [][Next]_vars

PostBound == \A g \in Gens : posts[g] <= 2

NoWriteToFreedSheet == ~crashed
\* The alive token of a controller is set only while its sheet's nodes are live.
AliveImpliesShown == \A g \in Gens : alive[g] => shown = g
=============================================================================
