# Standard developer review

The `review` profile builds optimized Release code without forensic rings and
enables the pinned shared diagnostics review facade. Quick engineering builds
also provide it. Player `release` builds exclude the facade and reject review
capabilities at the packaging boundary.

The normal launcher owns Play. The runtime then publishes its standard endpoint
and polls on its owner thread, including while paused. Without a review endpoint
environment no socket is created. The panel's profile selects the existing
application data directory before settings, save files and launcher state load.

Prepare accepts an optional native `state` path, preserving the existing loader's
eligibility and identity checks. Successful preparation runs through one normal
frontend frame and reports readiness after its picture is presented. Without a
snapshot the scene is `cold_start`. A refused restore reports `failed` and stays
paused. Restart relaunches through normal Play.

Resume disables the input script, clears its pending file/machine actions and
held inputs, releases TCP overrides and cancels quickload latches before live
control. Normal recording and Mods choices are preserved. Local preparation and
run control are refused during netplay.

PNG capture re-presents the retained final texture, selected crop and load-hold
overlay with the existing SDL layout, then reads the complete physical client
before swap. It executes no guest frame and does not capture the desktop. Both
fractional and ordinary presentations update that retained reference. Encoding,
JSON, endpoint publication and transport remain in the shared component.
