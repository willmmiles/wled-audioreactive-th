# wled-audioreactive-th -- @troyhacks AudioReactive for WLED 0.17

A port of @troyhacks' audio analysis from his WLED-MM work ([troyhacks/WLED](https://github.com/troyhacks/WLED), branch `P4_Experimental_Dev`) to a WLED 0.17 out-of-tree usermod. His code primarily targets the ESP32-P4; this port also builds and runs on classic ESP32.

This usermod lives somewhere in between the [MoonModules audioreactive usermod](https://github.com/MoonModules/WLED-AudioReactive-Usermod) and the [WLED v3 audioreactive usermod](https://github.com/wled/WLED-AudioReactive).  It's a personal stopgap: the WLED audioreactive maintainers are working on a new core that will adopt Troy's ideas, this will be retired once that lands.  Credit for the analysis belongs to @troyhacks; bugs in the port are ours.

## What you get over the stock audioreactive usermod

- 31-band RTA filter banks in place of the FFT
- A BS.1770 loudness meter, and a volume range slider (dB window) with a dB/amplitude scale toggle
- A tempo tracker with beat, bar, phrase, and downbeat
- A tempo panel in the main UI's title bar
- MoonModules (MoMo) audio sync, including the beat clock, alongside v2 sync so stock WLED receivers keep working

## Effects

The 31-band effects (`ar_rta_fx.cpp`, 2D) draw the third-octave bands:

- **GEQ 31-Band** — Troy's GEQ in RTA mode, drawn like the core's GEQ with palette bars and falling peaks
- **RTA Meter** — absolute band levels in a fixed dB window, with a loudness column at the right when this board is measuring its own input

The beat effects (`ar_beat_fx.cpp`, marked ☾🐺) are Troy's, and need the tempo tracker or a received MoMo beat:

- **Beat Strobe** — flashes 1, 2, or 4 times per bar, with attack and decay
- **Beat Counter** — four markers, one for each beat of the bar
- **Phrase** — sixteen markers, one for each beat of the four-bar phrase
- **Bar Mover** — a light that crosses the strip once per bar, arriving on the downbeat
- **Phrase Mover** — the same, once per phrase
- **Beat Wave** — the strip undulates on a curve with the beat as its period
- **Tracker** — moves like Bar Mover, with a trail that tightens as the tracker locks on
- **Beat Sweep** — a light sweeping on the beat over a ribbon drawn from the spectrum

## Building

Add the repository to `custom_usermods` in your `platformio_override.ini`:

```ini
custom_usermods = https://github.com/<you>/wled-audioreactive-th.git#main
; or a local clone:
; custom_usermods = symlink:///workspaces/wled-audioreactive-th
```

Leave the stock `audioreactive_v1` usermod out of the build: both register as `AudioReactive` under the same usermod ID.

### Tempo UI Panel

The tempo panel needs a WLED build with @willmmiles' prototype usermod UI manifest integration (`cdata.json`). Without it, the analysis and effects still work, but the panel won't appear.

### Build options

You can override these with `-D` in your build environment (see `th_compat.h`):

| Flag | Default | Notes |
|---|---|---|
| `AR_SAMPLE_RATE` | 24000 on classic ESP32 | Classic ESP32 runs out of CPU at 48 kHz |
| `AR_TEMPO_DEFAULT` | `false` | Tempo starts off, since v2 receivers ignore it; switch it on in the usermod settings |
| `AR_TASK_CORE` | `1` | Troy's choice |
| `AR_INPUT_TRIM_SPAN_DB` | `48.0f` | Reach of the input-level slider either side of 0 dB |

## Limitations

- Codec chips that need I2C setup (ES8388, ES8311, WM8978, and the like) won't work, because WLED 0.17 owns I2C through `Wire`. Plain I2S and PDM microphones are fine.
- v2 sync carries no tempo. A receiver gets the beat only from a MoMo sender.

## Tests

The host-side tests in `test/` run on your PC, not the device. Build commands are at the top of each file.

## License

EUPL v1.2, the same as WLED. See `LICENSE`.
