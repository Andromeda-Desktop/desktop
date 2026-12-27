---------------------------- MODULE SceneRefs ----------------------------
(* L1: an app keeps a raw pointer into the scene tree that every build replaces.
   Models: andromeda-app-kit/src/app/app_window.cpp AppWindow::buildScene (frees the old tree, then builds);
           link/window/src/home.cpp LinkApp::content, skyColumn (Home/pair/Mirror skip pageBody);
           link/window/src/link_app.cpp pageBody (resets m_photoGrid, m_feedList, m_conversationList),
           setOnThumbnail callback (derefs them between builds).
   Reset = "InBody": the shipped code, reset only on the pageBody path (must fail).
   Reset = "InContent": reset before any page is built (the fix). *)
EXTENDS Naturals, FiniteSets

CONSTANTS Reset, MaxBuilds

Pages == {"Home", "Photos", "Settings", "Mirror"}
BodyPages == {"Photos", "Settings"}    \* reached through pageBody
GridPages == {"Photos"}                \* build a grid and store its pointer
Null == 0

VARIABLES gen,      \* generation of the live tree; its nodes are the only live ones
          ref,      \* generation of the node the app points at, or Null
          page,
          asked,    \* thumbnail requests in flight (bound by a tile of a grid page)
          crashed

vars == <<gen, ref, page, asked, crashed>>

Init == gen = 1 /\ ref = Null /\ page = "Home" /\ asked = 0 /\ crashed = FALSE

\* AppWindow::buildScene: the old tree dies first, then the app builds page p into generation gen+1.
Build(p) ==
  /\ gen < MaxBuilds
  /\ gen' = gen + 1
  /\ page' = p
  /\ LET cleared == IF Reset = "InContent" \/ p \in BodyPages THEN Null ELSE ref
     IN ref' = IF p \in GridPages THEN gen + 1 ELSE cleared
  /\ asked' = IF p \in GridPages THEN asked + 1 ELSE asked
  /\ UNCHANGED crashed

\* A thumbnail reply: the callback derefs the stored pointer if it is not null.
Thumbnail ==
  /\ asked > 0
  /\ asked' = asked - 1
  /\ crashed' = (ref # Null /\ ref # gen)
  /\ UNCHANGED <<gen, ref, page>>

Next == (\E p \in Pages : Build(p)) \/ Thumbnail

Spec == Init /\ [][Next]_vars

NoDanglingDeref == ~crashed
\* Stronger: between builds the pointer names the live tree or nothing.
RefLiveOrNull == ref = Null \/ ref = gen
=============================================================================
