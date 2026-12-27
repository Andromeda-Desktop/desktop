## 13. Sound

Sounds confirm events the user did not watch happen. Never for hover, navigation, toggles or anything already
visible. freedesktop sound names; each under 500 ms (except ringtones); peak -12 dBFS; alert volume, muted by Focus.

| Event | Sound name |
|---|---|
| notification banner | message-new-instant |
| incoming call | phone-incoming-call (loops) |
| timer ended | alarm-clock-elapsed, every 2 s for up to 1 min; at full volume, in a Focus and with UI sounds off, because the user set it |
| volume key | audio-volume-change, once on key release |
| screenshot | screen-capture |
| device plugged / unplugged | device-added / device-removed |
| battery low (10 %, 5 %) | battery-low |
| blocked action | bell (only when no visible feedback is possible) |

