# CLX for Vuo

A [Vuo](https://vuo.org) node set that receives a live
[CLX](https://github.com/medcelerate/CLX-Spec) stream from Clockworks
(Server, Viewer or Gateway): deck state, track metadata, beats, the leader deck
and track waveforms.

![The example composition running](docs/output.jpg)

## Install

Copy `clockworks.clx.vuonode` into the Vuo modules folder and restart Vuo:

```
~/Library/Application Support/Vuo/Modules/
```

The nodes then appear in the Node Library under `clockworks.clx`. Built and
tested with Vuo 2.5.0 on macOS (arm64 and x86_64).

## Nodes

| Node | Inputs | Outputs |
|------|--------|---------|
| **Check CLX Deck** `clockworks.clx.deck` | Deck, Frames Per Second, Port, Multicast | Title, Artist, Is Playing, Position (s), Progress (0–1), Length (s), Bpm, Bars, Timecode (`HH:MM:SS:FF`) |
| **Check CLX Leader** `clockworks.clx.leader` | Port, Multicast | Leader Deck |
| **Receive CLX Beats** `clockworks.clx.receive.beats` | Deck, Port, Multicast | Beat (trigger, 1–4), Bar (trigger, bar number from 1) |
| **Make CLX Waveform Image** `clockworks.clx.waveform` | Deck, Width, Height, Use Track Colors, Color, Port, Multicast | Image |

- The *Check* and *Make* nodes update when an event hits their Refresh port;
  feed them from **Fire on Display Refresh**. **Receive CLX Beats** fires on its own.
- **Deck** is 1-based. Deck `0` follows the leader deck.
- **Bars** is CLX `Position2`, which is measured in bars.
- **Is Playing** is true while the deck's pitch is not 0.
- **Timecode** is non-drop-frame at **Frames Per Second**.
- Every node on the same port shares one socket, so you can use as many as you like.

### Network

The nodes listen for UDP on **Port** (default 3650) on every interface. On
start, and every 5 s for a sender whose track info hasn't arrived yet, they
send a join to the sender so it resends titles. Waveforms are requested from
the sender that owns the deck, retrying every 5 s up to five times.

Turn on **Multicast** to join the CLX group `239.0.0.1`. You need it to hear a
Clockworks Viewer's leader deck, and when several apps on one Mac listen on the
same port (unicast reaches only one of them).

## Example

[`examples/ShowClxDeck.vuo`](examples/ShowClxDeck.vuo) shows deck 1's title,
artist, timecode, BPM, bar, leader deck, beat and bar counts, and its waveform
with a playhead. It is also in the node set, so it appears under
**File › Open Example › clockworks.clx** in Vuo.

![The example composition in the editor](docs/editor.jpg)

## Build

Needs the [Vuo SDK](https://vuo.org/releases) (tested with 2.5.0):

```
VUO_SDK=/path/to/Vuo-SDK/framework ./build.sh
```

This writes `build/clockworks.clx.vuonode`. Add `INSTALL=1` to also copy it into
the modules folder. `VUO_SDK` defaults to `/Library/Developer/Vuo/framework`.

Vuo's compiler ships without the macOS `netinet`, `arpa` and `net` headers.
`ClxReceiver.c` declares the few socket structures it needs when they are
missing, and `src/compat/net/net_kev.h` is an empty stand-in for a header
Vuo's `sys/socket.h` includes.

## Testing without a sender

`tests/fake_clx.py` (Python 3, no dependencies) sends a playing deck, track
info, a leader packet and a waveform to `127.0.0.1:3650`:

```
python3 tests/fake_clx.py --deck 1 --bpm 124
```

`tests/live.c` runs the receiver outside Vuo, prints every deck and writes each
waveform to `deckN.ppm`:

```
clang -std=c11 -fblocks -O1 src/ClxReceiver.c tests/live.c -o live && ./live 10
```

## License

Apache 2.0
