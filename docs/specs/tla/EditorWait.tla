---------------------------- MODULE EditorWait ----------------------------
(* The Text Editor as a waiting editor (git commit, --wait): the exit status tells the waiting program whether
   each requested file holds what the user saved and accepted.
   Models: apps/editor/src/session.cpp WaitRequest::complete (a tab counts as accepted when it closes saved by the
           user, unmodified, not saving, not failed, at its requested path and without a conflict; the first close
           wins), WaitRequest::status (0 only when every target was accepted and its file is still the version the
           tab saved), write and its completion in wait mode (no drafts, no autosave), requestClose/ask (Don't
           Save closes with the edits dropped), allowExit (closing the window completes every tab);
           apps/editor/src/storage.cpp save (the expected version is checked as the file is replaced);
           apps/editor/src/session.cpp reload (an unmodified tab reads a changed file again: nothing the user saved).
   Guard = "Shipped": the code. Guard = "NoVersionCheck": status trusts the saved version without reading the
   file again (must fail). *)
EXTENDS Naturals

CONSTANTS Guard, Targets, MaxEdits, MaxVersion

VARIABLES seq, modified, saved, writing, wrev, wprior, disk, orig, closed, accepted

vars == <<seq, modified, saved, writing, wrev, wprior, disk, orig, closed, accepted>>

Init == /\ seq = [t \in Targets |-> 0]
        /\ modified = [t \in Targets |-> FALSE]
        /\ saved = [t \in Targets |-> FALSE]
        /\ writing = [t \in Targets |-> FALSE]
        /\ wrev = [t \in Targets |-> 0]
        /\ wprior = [t \in Targets |-> 0]
        /\ disk = [t \in Targets |-> [ver |-> 1, by |-> "Other", rev |-> 0]]
        /\ orig = [t \in Targets |-> 1]
        /\ closed = [t \in Targets |-> FALSE]
        /\ accepted = [t \in Targets |-> 0]

Edit(t) ==
  /\ ~closed[t] /\ seq[t] < MaxEdits
  /\ seq' = [seq EXCEPT ![t] = @ + 1]
  /\ modified' = [modified EXCEPT ![t] = TRUE]
  /\ UNCHANGED <<saved, writing, wrev, wprior, disk, orig, closed, accepted>>

Save(t) ==
  /\ ~closed[t] /\ ~writing[t]
  /\ writing' = [writing EXCEPT ![t] = TRUE]
  /\ wrev' = [wrev EXCEPT ![t] = seq[t]]
  /\ wprior' = [wprior EXCEPT ![t] = orig[t]]
  /\ UNCHANGED <<seq, modified, saved, disk, orig, closed, accepted>>

SaveDone(t) ==
  /\ writing[t]
  /\ writing' = [writing EXCEPT ![t] = FALSE]
  /\ IF disk[t].ver = wprior[t]
     THEN /\ disk' = [disk EXCEPT ![t] = [ver |-> @.ver + 1, by |-> "Tab", rev |-> wrev[t]]]
          /\ orig' = [orig EXCEPT ![t] = disk[t].ver + 1]
          /\ saved' = [saved EXCEPT ![t] = TRUE]
          /\ modified' = [modified EXCEPT ![t] = wrev[t] # seq[t]]
     ELSE /\ saved' = [saved EXCEPT ![t] = FALSE]
          /\ UNCHANGED <<disk, orig, modified>>
  /\ UNCHANGED <<seq, wrev, wprior, closed, accepted>>

\* Another program (or the user in a shell) changes the file.
External(t) ==
  /\ disk[t].ver < MaxVersion
  /\ disk' = [disk EXCEPT ![t] = [ver |-> @.ver + 1, by |-> "Other", rev |-> 0]]
  /\ UNCHANGED <<seq, modified, saved, writing, wrev, wprior, orig, closed, accepted>>

\* A tab without unsaved edits reads the changed file again (Session::reload).
Reload(t) ==
  /\ ~closed[t] /\ ~writing[t] /\ ~modified[t] /\ disk[t].ver # orig[t]
  /\ orig' = [orig EXCEPT ![t] = disk[t].ver]
  /\ saved' = [saved EXCEPT ![t] = FALSE]
  /\ UNCHANGED <<seq, modified, writing, wrev, wprior, disk, closed, accepted>>

\* The tab closes (unmodified, or "Don't Save", or the window closes): complete() records what was accepted.
Close(t) ==
  /\ ~closed[t] /\ ~writing[t]
  /\ closed' = [closed EXCEPT ![t] = TRUE]
  /\ accepted' = [accepted EXCEPT ![t] = IF saved[t] /\ ~modified[t] THEN orig[t] ELSE 0]
  /\ UNCHANGED <<seq, modified, saved, writing, wrev, wprior, disk, orig>>

Next == \E t \in Targets : Edit(t) \/ Save(t) \/ SaveDone(t) \/ External(t) \/ Reload(t) \/ Close(t)

Spec == Init /\ [][Next]_vars

VersionBound == \A t \in Targets : disk[t].ver <= MaxVersion

Current(t) == IF Guard = "NoVersionCheck" THEN TRUE ELSE disk[t].ver = accepted[t]
Accepted == \A t \in Targets : closed[t] /\ accepted[t] # 0 /\ Current(t)

\* Exit status 0 means each file holds the last text the user had in its tab, written by the editor.
AcceptMeansSaved == Accepted => \A t \in Targets : disk[t].by = "Tab" /\ disk[t].rev = seq[t]
\* A target never counts as accepted while the user's last edit is not on disk.
NoAcceptUnsaved == \A t \in Targets : accepted[t] # 0 => wrev[t] = seq[t]
=============================================================================
