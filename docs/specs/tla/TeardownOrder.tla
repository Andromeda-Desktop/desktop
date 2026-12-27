--------------------------- MODULE TeardownOrder ---------------------------
(* L5: shutdown destroys owner members one by one while a C library still holds callbacks that read them.
   Models: compositor/src/server/server.h member order (m_stepClients runs wl_display_destroy_clients; m_seat is destroyed
           before it), compositor/src/server/server.cpp dataControlFilter (reads server->seat()->wlr()),
           wlr_{ext_,}data_control_manager_v1_set_filter (the filter stays registered until wl_display_destroy),
           wlr_data_source_destroy -> set_selection -> control_send_selection -> device_allowed -> filter.
   Order = "Shipped": seat dies, then clients are destroyed (must fail).
   Order = "Fixed": a teardown step clears the filters before the seat dies.
   A client may or may not own a clipboard source; a selection may also change at any time before shutdown. *)
EXTENDS Naturals, Sequences

CONSTANTS Order

Steps == IF Order = "Fixed"
           THEN <<"ClearFilters", "DestroySeat", "DestroyClients", "DestroyDisplay">>
           ELSE <<"DestroySeat", "DestroyClients", "DestroyDisplay">>

VARIABLES pc,          \* 0 = running, k = steps 1..k done
          seatLive,
          filterSet,   \* the data-control filter is registered with wlroots
          ownsSource,  \* some client owns a clipboard source
          crashed

vars == <<pc, seatLive, filterSet, ownsSource, crashed>>

Init == pc = 0 /\ seatLive = TRUE /\ filterSet = TRUE /\ ownsSource \in BOOLEAN /\ crashed = FALSE

\* Any selection event runs the filter if it is registered; the filter reads the seat.
FilterRuns == filterSet /\ ~seatLive

\* While running, clients take and drop clipboard ownership; each change runs the filter.
Clipboard ==
  /\ pc = 0
  /\ ownsSource' \in BOOLEAN
  /\ crashed' = FilterRuns
  /\ UNCHANGED <<pc, seatLive, filterSet>>

Step ==
  /\ pc < Len(Steps)
  /\ pc' = pc + 1
  /\ LET s == Steps[pc + 1] IN
       CASE s = "ClearFilters" -> /\ filterSet' = FALSE /\ UNCHANGED <<seatLive, ownsSource, crashed>>
         [] s = "DestroySeat" -> /\ seatLive' = FALSE /\ UNCHANGED <<filterSet, ownsSource, crashed>>
         [] s = "DestroyClients" ->
              \* destroying a client that owns a source clears the seat selection and runs the filter
              /\ crashed' = (ownsSource /\ FilterRuns)
              /\ ownsSource' = FALSE
              /\ UNCHANGED <<seatLive, filterSet>>
         [] s = "DestroyDisplay" -> /\ filterSet' = FALSE /\ seatLive' = FALSE /\ UNCHANGED <<ownsSource, crashed>>

Next == Clipboard \/ Step

Spec == Init /\ [][Next]_vars

NoCallbackReadsFreedMember == ~crashed
\* Wherever the filter can still run, the seat it reads is alive.
FilterImpliesSeat == filterSet => seatLive
=============================================================================
