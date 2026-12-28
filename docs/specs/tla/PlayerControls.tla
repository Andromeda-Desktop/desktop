---------------------------- MODULE PlayerControls ----------------------------
(* The Player's floating controls: shown, fading or hidden, across fullscreen, width changes, picture in picture,
   menus, a held seek or file chooser, and rebuilds that wait for a held mouse button.
   Models: apps/player/src/player_app.cpp showControls (fade in, arm or stop the hide timer), the hide timer's
           callback (host check, pause, hold, menu or pointer over the bar re-arms), fadeControls (drive on the
           host's animations), resetControls (cancel on videoHost, shown at full mix), togglePip, windowClosed and
           forgetControls, buildContent (m_immersive from the built width, reset in bar mode, re-arm in a hiding mode),
           onState (pause change calls showControls);
           andromeda-app-kit/src/app/app_window.cpp prepareFrame (rebuild waits while a button is down) and the configure
           handler (a fullscreen change requests a rebuild); a window's animations die with it.
   The timer and the animation id are bare: the timer compares its host pointer with videoHost(), and the animation
   id only means something in the animation set of the window that issued it. A window generation stands for the
   address a reopened window may reuse.
   Guard = "Shipped": the code. Guard = "NoPipReset": togglePip without its resetControls (must fail). *)
EXTENDS Naturals

CONSTANTS Guard, MaxGen

None == "None"
NoAnim == [on |-> None, gen |-> 0, to |-> FALSE]
NoTimer == [on |-> None, gen |-> 0]

VARIABLES main, mainGen, pip, pipGen,
          fs,        \* the main window is fullscreen
          wide,      \* the main window is wide enough for the capsule
          immersive, \* m_immersive, as of the last build
          rebuild,   \* the main window has a rebuild requested
          button,    \* a mouse button is down in the main window
          paused,    \* paused, idle or at the end (keep-open pauses there)
          menu,      \* a context menu or popover is open on the main window
          hover,     \* the pointer is over the bar ("Bar") or not ("Away")
          hold,      \* a seek drag or the subtitle chooser is in progress
          ctl        \* [vis: m_controlsVisible, mix: m_controlsMix 0..2, anim, timer]

vars == <<main, mainGen, pip, pipGen, fs, wide, immersive, rebuild, button, paused, menu, hover, hold, ctl>>

Gen(w) == IF w = "Main" THEN mainGen ELSE pipGen
Host == IF pip THEN "Pip" ELSE IF main THEN "Main" ELSE None
HideMode(h, imm) == h = "Pip" \/ fs \/ imm

Fade(c, h, in) == [c EXCEPT !.vis = in, !.anim = [on |-> h, gen |-> Gen(h), to |-> in]]

\* showControls, with the pause state and m_immersive it reads.
Show(c, imm, p) ==
  IF Host = None THEN c
  ELSE LET c1 == IF ~c.vis THEN Fade(c, Host, TRUE) ELSE c
       IN [c1 EXCEPT !.timer = IF ~HideMode(Host, imm) \/ p THEN NoTimer ELSE [on |-> Host, gen |-> Gen(Host)]]

\* resetControls: cancels the animation in videoHost()'s set only.
Reset(c) == [vis |-> TRUE, mix |-> 2, timer |-> NoTimer,
             anim |-> IF c.anim.on = Host THEN NoAnim ELSE c.anim]

Unchanged(v) == UNCHANGED v

Init == /\ main = TRUE /\ mainGen = 1 /\ pip = FALSE /\ pipGen = 0
        /\ fs = FALSE /\ wide \in BOOLEAN /\ immersive = FALSE /\ rebuild = TRUE /\ button = FALSE
        /\ paused \in BOOLEAN /\ menu = FALSE /\ hover = "Away" /\ hold = FALSE
        /\ ctl = [vis |-> TRUE, mix |-> 2, anim |-> NoAnim, timer |-> NoTimer]

\* Pointer entry or motion over the host's video or bar.
Motion == /\ Host # None
          /\ hover' \in {"Away", "Bar"}
          /\ ctl' = Show(ctl, immersive, paused)
          /\ UNCHANGED <<main, mainGen, pip, pipGen, fs, wide, immersive, rebuild, button, paused, menu, hold>>

PauseToggle == /\ Host # None
               /\ paused' = ~paused
               /\ ctl' = Show(ctl, immersive, ~paused)
               /\ UNCHANGED <<main, mainGen, pip, pipGen, fs, wide, immersive, rebuild, button, menu, hover, hold>>

\* showMenu and openTracks call showControls when the main window hosts the video.
OpenMenu == /\ Host = "Main" /\ ~menu
            /\ menu' = TRUE
            /\ ctl' = Show(ctl, immersive, paused)
            /\ UNCHANGED <<main, mainGen, pip, pipGen, fs, wide, immersive, rebuild, button, paused, hover, hold>>

CloseMenu == /\ menu
             /\ menu' = FALSE
             /\ UNCHANGED <<main, mainGen, pip, pipGen, fs, wide, immersive, rebuild, button, paused, hover, hold, ctl>>

StartHold == /\ Host = "Main" /\ ~hold
             /\ hold' = TRUE
             /\ UNCHANGED <<main, mainGen, pip, pipGen, fs, wide, immersive, rebuild, button, paused, menu, hover, ctl>>

\* The seek and volume drag ends and the chooser's answer call showControls (the chooser only for the host).
EndHold == /\ hold
           /\ hold' = FALSE
           /\ ctl' = IF Host = "Main" THEN Show(ctl, immersive, paused) ELSE ctl
           /\ UNCHANGED <<main, mainGen, pip, pipGen, fs, wide, immersive, rebuild, button, paused, menu, hover>>

Press == /\ main /\ ~button
         /\ button' = TRUE
         /\ UNCHANGED <<main, mainGen, pip, pipGen, fs, wide, immersive, rebuild, paused, menu, hover, hold, ctl>>

Release == /\ button
           /\ button' = FALSE
           /\ UNCHANGED <<main, mainGen, pip, pipGen, fs, wide, immersive, rebuild, paused, menu, hover, hold, ctl>>

ToggleFullscreen == /\ main
                    /\ fs' = ~fs
                    /\ wide' \in IF ~fs THEN {TRUE} ELSE BOOLEAN
                    /\ rebuild' = TRUE
                    /\ UNCHANGED <<main, mainGen, pip, pipGen, immersive, button, paused, menu, hover, hold, ctl>>

\* An interactive resize relayouts only; the size it ends at requests the rebuild.
Resize == /\ main /\ ~fs
          /\ wide' = ~wide
          /\ rebuild' = TRUE
          /\ UNCHANGED <<main, mainGen, pip, pipGen, fs, immersive, button, paused, menu, hover, hold, ctl>>

Build == /\ main /\ rebuild /\ ~button
         /\ LET imm == ~pip /\ wide
            IN /\ immersive' = imm
               /\ ctl' = IF pip THEN ctl
                         ELSE IF ~fs /\ ~imm THEN Reset(ctl)
                         ELSE IF ctl.vis /\ ctl.timer = NoTimer THEN Show(ctl, imm, paused)
                         ELSE ctl
         /\ rebuild' = FALSE
         /\ UNCHANGED <<main, mainGen, pip, pipGen, fs, wide, button, paused, menu, hover, hold>>

TimerFire ==
  /\ ctl.timer # NoTimer
  /\ LET h == ctl.timer.on
         off == [ctl EXCEPT !.timer = NoTimer]
     IN ctl' = IF h # Host \/ paused \/ ~HideMode(h, immersive) THEN off
               ELSE IF h = "Main" /\ hold THEN off
               ELSE IF (h = "Main" /\ menu) \/ hover = "Bar" THEN Show(ctl, immersive, paused)
               ELSE [Fade(ctl, h, FALSE) EXCEPT !.timer = NoTimer]
  /\ UNCHANGED <<main, mainGen, pip, pipGen, fs, wide, immersive, rebuild, button, paused, menu, hover, hold>>

AnimStep == /\ ctl.anim # NoAnim
            /\ LET target == IF ctl.anim.to THEN 2 ELSE 0
                   next == IF ctl.mix < target THEN ctl.mix + 1 ELSE IF ctl.mix > target THEN ctl.mix - 1 ELSE target
               IN ctl' = [ctl EXCEPT !.mix = next, !.anim = IF next = target THEN NoAnim ELSE ctl.anim]
            /\ UNCHANGED <<main, mainGen, pip, pipGen, fs, wide, immersive, rebuild, button, paused, menu, hover, hold>>

\* togglePip on: resetControls while the main window still hosts, then PiP hosts, hidden if playing.
OpenPip == /\ main /\ ~pip /\ ~menu /\ ~hold /\ ~button
           /\ pipGen < MaxGen
           /\ LET c1 == IF Guard = "Shipped" THEN Reset(ctl) ELSE ctl
              IN ctl' = IF paused THEN c1 ELSE [c1 EXCEPT !.vis = FALSE, !.mix = 0]
           /\ pip' = TRUE /\ pipGen' = pipGen + 1
           /\ rebuild' = TRUE
           /\ UNCHANGED <<main, mainGen, fs, wide, immersive, button, paused, menu, hover, hold>>

\* togglePip off or the PiP window closed: the main window opens again first if it was closed; windowClosed(pip)
\* resets while PiP still hosts, and PiP's animations die with it.
ClosePip == /\ pip
            /\ main \/ mainGen < MaxGen
            /\ LET c1 == Reset(ctl)
               IN ctl' = [c1 EXCEPT !.anim = IF c1.anim.on = "Pip" THEN NoAnim ELSE c1.anim]
            /\ pip' = FALSE
            /\ IF main THEN UNCHANGED <<main, mainGen, fs, wide, immersive>>
               ELSE /\ main' = TRUE /\ mainGen' = mainGen + 1 /\ fs' = FALSE /\ wide' \in BOOLEAN
                    /\ immersive' = FALSE
            /\ rebuild' = TRUE
            /\ UNCHANGED <<pipGen, button, paused, menu, hover, hold>>

\* The user closes the main window while PiP plays on: forgetControls clears the transport only.
CloseMain == /\ main /\ pip
             /\ main' = FALSE
             /\ ctl' = [ctl EXCEPT !.anim = IF ctl.anim.on = "Main" THEN NoAnim ELSE ctl.anim]
             /\ immersive' = FALSE /\ menu' = FALSE /\ hold' = FALSE /\ button' = FALSE /\ fs' = FALSE
             /\ rebuild' = FALSE
             /\ UNCHANGED <<mainGen, pip, pipGen, wide, paused, hover>>

Next == \/ Motion \/ PauseToggle \/ OpenMenu \/ CloseMenu \/ StartHold \/ EndHold \/ Press \/ Release
        \/ ToggleFullscreen \/ Resize \/ Build \/ TimerFire \/ AnimStep \/ OpenPip \/ ClosePip \/ CloseMain

Spec == Init /\ [][Next]_vars /\ WF_vars(TimerFire) /\ WF_vars(AnimStep) /\ WF_vars(Build)

TypeOK == /\ ctl.mix \in 0..2 /\ ctl.vis \in BOOLEAN
          /\ ctl.anim.on \in {None, "Main", "Pip"} /\ ctl.timer.on \in {None, "Main", "Pip"}

\* The animation id is driven and cancelled in the host's set, and the hide timer's host check means what it says.
AnimOnHost == ctl.anim = NoAnim \/ (ctl.anim.on = Host /\ ctl.anim.gen = Gen(Host))
TimerOnHost == ctl.timer = NoTimer \/ (ctl.timer.on = Host /\ ctl.timer.gen = Gen(Host))
\* With no fade running, the bar's opacity matches its visibility: no half-faded or invisible-but-hittable bar.
Settled == ctl.anim = NoAnim => ctl.mix = (IF ctl.vis THEN 2 ELSE 0)
\* No hide is pending for hidden controls.
HiddenHasNoTimer == ~ctl.vis => ctl.timer = NoTimer
\* A built windowed bar never hides.
BarShown == (Host = "Main" /\ ~rebuild /\ ~fs /\ ~immersive) => ctl.vis
\* Paused, idle or ended: the controls are up.
PausedShown == (paused /\ Host # None) => ctl.vis

\* Playing in a hiding mode with the user idle and away from the bar, shown controls hide.
Quiet == Host # None /\ ~paused /\ HideMode(Host, immersive) /\ ~menu /\ hover = "Away" /\ ~hold /\ ~button /\ ~rebuild
HidesWhenQuiet == [](ctl.vis /\ Quiet => <>(~ctl.vis \/ ~Quiet))
=============================================================================
