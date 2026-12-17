---------------------------- MODULE SceneNodeRef ----------------------------
(* L6: an object keeps a raw pointer to a wlr_scene node that a parent tree it does not own can free recursively.
   Models: compositor/src/scene/surface_blur.cpp SurfaceBlur (m_node, hide/show/destroy check only m_node != nullptr),
           compositor/src/shell/popup.cpp (blur node created under the popup's xdg scene tree; onUnmap -> m_blur.hide();
           the Popup lives until the xdg popup's destroy),
           compositor/src/shell/view.cpp View::~View -> wlr_scene_node_destroy(m_sceneTree) (frees the popup tree),
           server teardown: clearRegistry/clearLayerSurfaces run before wl_display_destroy_clients (unmap, destroy).
   Track = "None": the shipped SurfaceBlur (must fail). Track = "DestroyListener": SurfaceBlur listens to its node's
   destroy event and forgets the node (the fix). *)
EXTENDS Naturals

CONSTANTS Track

VARIABLES parentLive,  \* the window's scene tree (owner of the popup's xdg tree and the blur node)
          nodeLive,    \* the blur node
          ref,         \* SurfaceBlur holds the node pointer
          mapped,      \* the popup surface is mapped
          popupLive,   \* the Popup object (listeners attached)
          crashed

vars == <<parentLive, nodeLive, ref, mapped, popupLive, crashed>>

Init == parentLive = TRUE /\ nodeLive = FALSE /\ ref = FALSE /\ mapped = FALSE /\ popupLive = TRUE /\ crashed = FALSE

\* Map creates the blur node under the popup tree when there is none, and shows it.
Map ==
  /\ popupLive /\ parentLive /\ ~mapped
  /\ mapped' = TRUE
  /\ IF ref THEN UNCHANGED <<nodeLive, ref>> ELSE nodeLive' = TRUE /\ ref' = TRUE
  /\ UNCHANGED <<parentLive, popupLive, crashed>>

\* Unmap hides the node through the pointer (wlr_scene_node_set_enabled walks node->parent).
Unmap ==
  /\ popupLive /\ mapped
  /\ mapped' = FALSE
  /\ crashed' = (ref /\ ~nodeLive)
  /\ UNCHANGED <<parentLive, nodeLive, ref, popupLive>>

\* The window dies first (View::~View or registry teardown): its tree and every node under it are freed.
DestroyParent ==
  /\ parentLive
  /\ parentLive' = FALSE
  /\ nodeLive' = FALSE
  /\ ref' = IF Track = "DestroyListener" THEN FALSE ELSE ref
  /\ UNCHANGED <<mapped, popupLive, crashed>>

\* The xdg popup is destroyed: SurfaceBlur::destroy frees the node if it still holds one, then the Popup goes.
DestroyPopup ==
  /\ popupLive
  /\ popupLive' = FALSE
  /\ crashed' = (ref /\ ~nodeLive)
  /\ nodeLive' = FALSE
  /\ ref' = FALSE
  /\ mapped' = FALSE
  /\ UNCHANGED parentLive

Next == Map \/ Unmap \/ DestroyParent \/ DestroyPopup

Spec == Init /\ [][Next]_vars

NoUseOfFreedNode == ~crashed
\* The pointer is held only while the node lives.
RefImpliesLive == ref => nodeLive
=============================================================================
