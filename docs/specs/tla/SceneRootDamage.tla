--------------------------- MODULE SceneRootDamage ---------------------------
(* A surface repaints only its damage into a reused buffer (EGL buffer age), so every change since that buffer was
   last drawn must be in the damage history or force a full repaint. Replacing the scene root damages nothing: the
   old tree's pixels have no nodes left to damage them. The Player's ghost capsule (a second, stale control bar).
   Models: andromeda-ui/src/render/render_target.h takeDamageReset and forgetPixels,
           andromeda-ui/src/render/render_context.cpp renderScene (full-repaint reasons, buffer age through
           DamageHistory::regionFor, a failed beginFrame loses the collected damage),
           andromeda-ui/src/platform/surface.cpp setSceneRoot,
           andromeda-app-kit/src/app/app_window.cpp buildScene (frees the old root, then allocates the new one: the
           allocator may hand back the freed address).
   Reset = "Address": the root's address decides the full repaint, the shipped bug (must fail).
   Reset = "Forget": setSceneRoot forgets the pixels (the fix). *)
EXTENDS Naturals

CONSTANTS Reset, Addrs, Buffers, MaxChanges

NoAddr == "NoAddr"

\* A node edit damages its own rect and is always repainted right; only changes that leave no damage are modelled.
VARIABLES changes,    \* undamaged changes so far (bounds the model)
          root,       \* address of the current root
          seenRoot,   \* Reset = "Address": m_damageRoot
          forgot,     \* Reset = "Forget": the pixels were forgotten (m_damageWidth = 0)
          missed,     \* per buffer: a change since it was drawn left no damage and no full frame covered it since
          pix         \* per buffer: "Undef" (never drawn: age 0), "Fresh" or "Stale" (shows a tree that is gone)

vars == <<changes, root, seenRoot, forgot, missed, pix>>

Init == /\ changes = 0 /\ root \in Addrs /\ seenRoot = NoAddr /\ forgot = TRUE
        /\ missed = [b \in Buffers |-> FALSE] /\ pix = [b \in Buffers |-> "Undef"]

\* buildScene frees the old root and allocates the new one, maybe at the same address; then setSceneRoot.
ReplaceRoot == /\ changes < MaxChanges
               /\ changes' = changes + 1
               /\ root' \in Addrs
               /\ missed' = [b \in Buffers |-> TRUE]
               /\ forgot' = (Reset = "Forget" \/ forgot)
               /\ UNCHANGED <<seenRoot, pix>>

\* beginFrame fails: the frame's collected damage is lost, and the next frame must repaint everything.
FailFrame == /\ changes < MaxChanges
             /\ changes' = changes + 1
             /\ missed' = [b \in Buffers |-> TRUE]
             /\ seenRoot' = IF Reset = "Address" THEN NoAddr ELSE seenRoot
             /\ forgot' = (Reset = "Forget" \/ forgot)
             /\ UNCHANGED <<root, pix>>

FullRepaint == \/ Reset = "Address" /\ seenRoot # root
               \/ Reset = "Forget" /\ forgot

\* The compositor hands back any buffer. A full frame enters the damage history as the whole surface, so every
\* buffer's next partial repaint covers it; a partial repaint of a buffer that missed a change leaves it stale.
Draw(b) == /\ IF pix[b] = "Undef" \/ FullRepaint
              THEN /\ pix' = [pix EXCEPT ![b] = "Fresh"]
                   /\ missed' = [x \in Buffers |-> FALSE]
              ELSE /\ pix' = [pix EXCEPT ![b] = IF missed[b] \/ pix[b] = "Stale" THEN "Stale" ELSE "Fresh"]
                   /\ UNCHANGED missed
           /\ seenRoot' = root /\ forgot' = FALSE
           /\ UNCHANGED <<changes, root>>

Next == ReplaceRoot \/ FailFrame \/ \E b \in Buffers : Draw(b)

Spec == Init /\ [][Next]_vars

\* No presented buffer keeps pixels of a tree that is gone.
NoStalePixels == \A b \in Buffers : pix[b] # "Stale"
=============================================================================
