# CLX

Nodes that receive deck data from a Clockworks CLX sender (Clockworks Server, Viewer or Gateway) over UDP.

- **Check CLX Deck** — title, artist, play state, position, timecode, BPM and bars of one deck.
- **Check CLX Leader** — the leader (live) deck a Clockworks Viewer announces.
- **Receive CLX Beats** — fires on every beat and bar of a playing deck.
- **Make CLX Waveform Image** — the whole-track waveform of the track on a deck.

Deck 0 follows the leader deck. All nodes on the same port share one socket.
