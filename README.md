# Muzitron

An instrument plugin for Akai MPC standalone hardware, by Wes Howe.

Defaults are set to match the solo in Runaway (Del Shannon)

## Build

```
python tools/build.py plugins/Muzitron
python tools/package.py plugins/Muzitron
```

## Project layout

- `plugin.json` - manifest (name, manufacturer, uid). The `uid` must match the C++ `uniqueId`.
- `src/Muzitron.cpp` - the plugin source (parameters, MIDI handling, DSP).
- `ui.json` - which parameters appear on the MPC screen, in which order.
- `build/` - build output (the deployable `Wes Howe - VST - Muzitron` folder lives here).
- `dist/` - zips produced by `package.py`.
