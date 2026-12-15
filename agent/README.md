# Notes for future work

## Radio first

MeshCore must never depend on the internet.

Every feature works fully on the radio alone: names, hop resolution, last heard, the map, delivery, and tools. CoreScope and any other internet data only enrich a screen when that source is reachable. Label it as CoreScope when you show it. If CoreScope is off, unreachable, or slow, the radio path still renders. Do not block, wait, retry in the UI thread, or raise an error because a directory or feed did not answer.

Last heard follows that order: a directory `last_seen` only when CoreScope is enabled and reachable right now (label `CoreScope`), otherwise the time this radio heard the hop on the Pi clock (label `radio`), otherwise `never heard`. A missing directory timestamp is not a failure.
