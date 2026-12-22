Show Wave (v1.0.0)

An RF-inspired, 8-voice wave-interference synthesizer for Akai MPC Standalone, plus macOS and Windows MPC desktop software.
By Wesley Howe. Built as a single standalone C++ file with the Akai MPC Plugin Builder SDK 1.2 (MIT).

How It Works

Inspired by shortwave radio (DSB-SC double sideband suppressedcarrier modulation) and the 1967 era flanging.

Controls (4 Tabs)

CARRIER Tab
   - Wave Blend (0–100%, default 45%): Blends between a falling sawtooth wave and a 50% square wave.
   - Carrier Suppress (0–100%, default 100%): Cancels the fundamental frequency of each note while leaving all upper harmonics intact—inspired by suppressed-carrier (DSB-SC) radio transmission. At 0% you hear a normal full waveform; at 100% the fundamental is stripped out (over 80 dB of suppression) for a hollow, shimmering "missing-fundamental" tone.
   - Harmonics (10–100%, default 80%): Gentle spectral-tilt low-pass control that rolls off upper harmonics for a darker bed (10%) or opens them up for bright, cutting overtones (100%).
   - Stereo Spread (0–100%, default 60%): Distributes active polyphonic voices across the stereo field using constant-power panning (0% = dead center mono, 100% = wide stereo).
   - Attack (1–3000 ms, default 250 ms): How quickly each note rises Note-On. Short times give immediate plucks/leads; long times create slow cinematic swells.
   - Release (10–5000 ms, default 800 ms): How long each note rings out after Note-Off or Sustain release.
   - Output (-24.0 to +6.0 dB, default -6.0 dB): Master output level trim.
   - Vib Rate (Off to 12.0 Hz in 0.1 Hz steps, default Off): Speed of a sine-wave pitch vibrato LFO. Set to Off (0.0) to bypass vibrato completely.
   - Vib Depth (0.0–12.0 semitones, default 0.5): Pitch vibrato excursion (± semitones around the note).
   - Reset CARRIER: Restores all CARRIER controls to default values.

PHASE Tab
   - Delay Depth (0.0–15.0 ms in 0.1 ms steps, default 3.5 ms): Sweep range variable delay. Larger values produce deeper flanging and pitch-doppler motion.
   - Phase Rate (0.02–12.0 Hz, default 0.30 Hz): Speed of the per-voice LFO driving the variable delay.
   - Phase Shape (Sine, Triangle, Saw, Square, default Sine): Waveform of the phase-delay LFO. Continuous Saw uses a softened end ramp to prevent abrupt clicks.
   - Voice Spread (0–100%, default 35%): Offsets LFO start position across polyphonic voices so chords shimmer independently rather than sweeping in lockstep.
   - Polarity (Invert / Sum, default Invert): Switches the delayed tap between inverted subtraction creating cancellation null and additive summing for a warmer comb.
   - Feedback (-85%` to +85%`, default +15%): Routes the filtered delay output back into the delay line. Positive values accentuate even resonances; negative values produce hollow notches.
   - Reset PHASE: Restores all PHASE Tab controls to default values.

BANDPASS Tab
   - Center Freq (80–8000 Hz, default 950 Hz): Base center frequency of the stereo bandpass formant filter.
   - Width (Q, sharpness) (0.30–12.00, default 0.85): Narrowness of the bandpass window. Low valuesgive a wide, cinematic sweep; high values yield a sharp resonant peak.
   - Sweep Depth (0–100%, default 65%): How far the bandpass LFO sweeps filter center frequency around below Center Freqequency.
   - Sweep Rate (0.02–15.0 Hz, default 0.18 Hz): Speed of the bandpass sweep LFO. In One-Shot mode, 1/Sweep Rate is the total sweep duration in seconds.
   - Sweep Shape (Sine, Triangle, Saw Up, Saw Down, Square, Stepped, default Sine): Waveform shape driving the bandpass sweep. Saw Up and Saw Down have softened end ramps.
   - Sweep Mode (Continuous / One-Shot, default Continuous): Switches the bandpass sweep between a continuous LFO and a per-voice envelope triggered by Note-On that runs once and holds at its endpoint).
   - Filter Mix (0–100%, default 85%): Dry/wet blend between the flanged signal and the bandpass output sweep.
   - Reset BANDPASS: Restores all BANDPASS Tab controls to default values.

MIDI Tab
   - Polyphonic (8 Voices / Mono, default 8 Voices): Switches between 8-voice polyphony and single-voice monophonic mode with last-note priority.
   - CC1 Wheel (Off, Center Freq, Sweep Depth, Sweep+Phase, default Center Freq): Assigns a mod wheel (CC1) to the names function.
   - CC74 (On / Off, default On): Enables MIDI CC74 (filter/brightness) to control Width (Q).
   - CC76 (On / Off, default On): Enables MIDI CC76 (vibrato/mod rate) to control Sweep Rate.
   - Swell CC11 (0–100%, default `100%`): Master expression/volume swell, mirrored to MIDI `CC11` for expression pedals or controller sliders.
   - Bend Range (0–12 semitones in integer steps, default 2): Pitch-wheel bend range in semitones.
   - Glide (Off to 2000 ms, default Off): Monophonic portamento time when Polyphonic is off. Glides smoothly in pitch between notes.
   - Reset MIDI: Restores all MIDI Tab controls to default values.



Installing on Your MPC

Copy the folder:
VST2 Plugins/Wes Howe - VST - Show Wave into a folder named exactly VST2 Plugins at the root of an SD card, USB drive, or internal drive, then power-cycle the MPC.

License

MIT License — Copyright (c) 2026 Wesley Howe. See LICENSE and LICENSE-inMusic-SDK.txt.

