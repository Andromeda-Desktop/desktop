# App contracts

Three rules for every Andromeda app and for the shell itself. The compiler or `just core-check` refuses code that breaks one.

## 1. A message says what a tap opens

- Every message the shell or an Andromeda app shows names its target: a file, items selected in their folder, a Settings
  page, an app, an action of an app (one note), a row of the Activity window, a link, or nothing. "Nothing" is written
  out; leaving the target out does not compile.
- Nothing is for a plain confirmation and for a failure with nowhere to go. A message with a useful place names it.
- The notification panel is a target of one message only: the one that sums up what arrived unseen (the Focus summary).
- The target is data, saved with the message. A tap on the popup and a tap in the notification panel, also after the
  popup ended or the shell restarted, open the same thing.
- One opener carries targets out, with the activation token of the tap. A target that is gone (a deleted file) says so.
- A tap on a message whose target is nothing dismisses the popup. It never opens the notification panel.
- A button names a target too, or runs code of its sender (Restore, Stop, Eject). Code buttons live as long as the popup.
- Messages of other apps keep the desktop notification protocol: "default" goes to the sender, without one the app opens.

## 2. An app that owns a name answers on it

- An app exports the objects of its bus name in `exportObjects()`, which runs before the first message is read.
- A call that needs the app up is held with `whenStarted()` and answered then. No call is refused because the app starts.

## 3. A switch moves at once

- The service that owns a value holds the wish (`Requested<T>`, `core/requested.h`). Every view reads the wanted value.
- A switch stays usable while the answer is out; the newest press wins. A refusal or a timeout shows the real value again
  and says why.
- No time limit runs while the backend has not answered (a password prompt may stand for minutes). The limit for the
  real value to match starts with the reply.
- A backend that cannot take a newer choice while one runs (a recursive permission change) keeps the newest choice of
  each control and applies it after the running one: never two at once, never dropped.
- No view keeps its own pending flag, and nothing on the main loop waits for a command or a bus call.
