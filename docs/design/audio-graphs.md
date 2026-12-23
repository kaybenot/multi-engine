# Audio graphs: the Audio Designer in windows, graphs of effects, generated sounds

Design note. Before it: [audio-workstation.md](audio-workstation.md) (the timeline, plugins, instruments, the designer with
tabs). Asked for: a designer that is easier to find one's way in. A double-click should open what was clicked (notes: a
keyboard to play; a sound: nodes that put effects on it), effects should be graphs (one per sound, one for the event with what
only makes sense there), and sounds should be possible to make inside the engine, by people and by AI assistants.

## 1. Decisions

| Part | Decision | Why |
|---|---|---|
| Tabs under the arrangement | Gone; a window per clip, track, event, instrument, modulation, transitions | A tab shows "what is selected", which had to be guessed, and only one thing at a time |
| Adding | A double-click on empty space lists everything that can be there | Instruments were behind *Add track > Instrument track*, notes behind a second step: people looked for a MIDI file |
| Tracks | One track may hold sounds and notes | "Audio track" and "instrument track" were a rule of the engine, not of music |
| Graph of a clip | `AudioClip::chain`, run as a strip of its own (a *lane*) that ends in its track | The same mixer code as tracks; clips without a chain cost nothing new |
| Graph format | The same list of elements with optional `in` links; `me.in` / `me.out` are the ends | Old files stay valid and sound bit for bit the same; a graph without splits is written as the plain list |
| Modulations in graphs | Nodes that show the event's `modulations`, not a second kind of modulation | One place they are stored, one way they run; the Modulation window shows the same ones |
| Spatialize | A node in the event's graph only; it stands for `spatial` | Placing one clip of an event elsewhere would need an instance of its own: nest an event for that |
| Generated sounds | A new asset, `.soundgraph`, decoded like a sound file | Everything that takes a sound takes a graph: playlists, banks, freezing, the sampler |
| Cost in games | Builds render graphs to `.wav`; only instruments run them live | A one-shot made of 20 nodes costs what a `.wav` costs |
| Per sample | Nodes run sample by sample in blocks of 32, with oversampling (1, 2, 4) of the whole graph | Feedback through a formula or a delay works; aliasing is handled in one place |

## 2. Approaches considered

- **A node graph in place of the timeline** (as in some middleware): sounds in time are what a timeline is good at, and
  the request kept it.
- **One graph for the whole event with clips as nodes**: does not scale past a few clips, and the graph of one sound would be
  a part of a large picture.
- **Rendering a clip's effects into a new sound file**: no live parameters, and a file to keep in step.
- **Running graphs live in the game for every sound**: the cost of a scene would depend on how its sounds were made. Kept
  for instruments, where every note differs.
- **A scripting language (Faust, Csound) for sounds**: powerful, but a second language and a compiler to ship. The *Formula*
  node covers what nodes do not, and is run by a small stack machine.

## 3. Design

### Effect graphs (`me/audio/ChainGraph.h`)

`planChain()` orders the elements, finds the links and leaves out what does not reach the end. An unwired chain is planned as
the line it always was. The edit functions (`addToChain`, `linkChain`, ...) are shared by the editor and tests. A new wire
while an event plays crossfades from the old plan to the new one; a level of a link just moves.

A clip with a chain is a lane: strip `tracks.size() + n`. Its sound (for notes: its own copy of the track's instrument) goes
through the chain and then into the track, before the track's volume.

### Sound graphs (`me/audio/SoundGraph.h`)

`SoundGraphProgram::build()` checks and orders the graph once; `SoundGraphVoice` runs it and allocates nothing after its
start. Random nodes are seeded by the graph's seed and the node's id: the same file gives the same samples on every machine
that rounds alike, and moving a node on the canvas changes nothing. A *Delay* may close a loop of nodes.

Decoding threads have no asset database, so the main thread shares where the sounds of *Recording* nodes are
(`shareSoundPaths`).

`analyzeSound()` gives assistants numbers for what people hear: attack, decay, brightness, pitch, noisiness and their course.

### The designer

`AudioDesignerWindows.cpp` holds the windows. A window names its clip or track by id, so it follows a clip that moves to another
track and closes when it is removed; undo works in each of them, on the one document. `ChainGraphView` draws all three kinds of
effect graphs, `SoundGraphEditor` the generated sounds; both on the editor's `NodeCanvas`.

The keyboard (`LiveKeys`) plays a silent, endless copy of the event with only the instrument's track, whose keys are pressed with
`AudioEngine::note()`: what is played sounds through the clip's, the track's and the event's effects. Recording loops the clip
in the preview's copy of the event and writes a note when its key is let go.

## 4. What stays open

- A graph that uses a recording is not rendered again when only that recording changes on disk.
- Effect chains of mixer buses are still lists (the format allows graphs there; the mixer draws strips).
