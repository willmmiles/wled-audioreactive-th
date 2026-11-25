// The beat effects from troyhacks' WLED-MM branch (wled00/FX.cpp, HEAD 2c9d4c9c), ported to
// WLED 0.17 as usermod effects. The code between the markers is his, changed only where the
// APIs differ: effects return void, the AR data comes from UsermodManager, random8() is
// hw_random8(), and setPixelColor() takes an int index.
#include "wled.h"
#include "ar_publish.h"

void mode_static(void);  // the core's Solid effect (wled00/FX.cpp), the fallback when there is no beat

// FX.cpp-private names in both cores.
#define PALETTE_SOLID_WRAP (paletteBlend == 1 || paletteBlend == 3)
#ifndef NUM_GEQ_CHANNELS
  #define NUM_GEQ_CHANNELS 16
#endif

// ---- troyhacks: begin ------------------------------------------------------

// ---------------------------------------------------------------------------
// The beat clock.
//
// Every effect that moves with the music asks the SAME question, and gets
// the SAME answer.  arGetBeatSource() (wled00/ar_publish.cpp) is the ONE
// arbitration between the Pioneer deck and the AudioReactive estimator, so
// two effects on the wall cannot disagree about where the beat is.
//
// The clock turns that answer into what an effect needs:
//
//   beat        1..4, 1 = the downbeat
//   beatPhase   0..1 through the current BEAT
//   barPhase    0..1 through the current BAR (four beats)
//   bpm         the rate
//   live        1 when the clock is the MUSIC'S
//
// When there is no beat, live is 0 and the effect runs its OWN clock - the
// one it has always run on.  A board with the audio off must still be
// useful, so nothing here ever fabricates a rate.  The Beat Strobe's rule
// (no rate, no picture) is kept by NOT answering, not by guessing.
// ---------------------------------------------------------------------------
struct BeatClock {
  float    bpm;
  float    beatPhase;      // 0..1 through the current beat
  float    barPhase;       // 0..1 through the bar (four beats)
  uint8_t  beat;           // 1..4, 1 = downbeat; 0 when there is no beat
  uint8_t  live;           // 1 when the clock is the music's
  uint8_t  downbeatKnown;  // 1 when beat 1 is the deck's, or the user's
  uint8_t  fromProLink;    // 1 when the deck is driving
  // The BEAT COUNTER: the master's, for the source that is driving.
  //
  // It RESTARTS when the user marks the downbeat - that is the master
  // tempo's own rule - so it realigns with the mark instead of carrying
  // on from wherever it had got to.
  //
  // It is NOT what the effects count on.  With a deck driving it is the
  // deck's own count, and that rides the status stream, which is not the
  // beat rate - so it jumps two or three beats at a time.  The BAR NUMBER
  // below is the counter the effects use: it is on the grid's own phase,
  // so it is exact.
  uint32_t beatCount;
  // The BAR NUMBER - on the grid the phase runs on.
  //
  // It is the bar the music is in: the phase is the position within the
  // bar, and this says which bar that is.  The counter above cannot answer
  // it - with a deck driving, that count is the deck's position in the
  // song, and it rides the status stream, which is not the beat rate, so
  // its bar boundary can be a beat away from the phase's.
  uint32_t barCount;
  // The SONG'S PHRASE: the structure the music is in, when the source
  // knows it.  The FILL is a flag on top of the phrase's type, not a type
  // of its own.
  uint8_t  phraseOn;      // 1 when there is a phrase
  uint8_t  phraseFill;    // 1 when the phrase is a FILL
  uint8_t  phraseKind;    // the phrase's TYPE
};

static BeatClock beatClock(bool ignoreProLink = false) {
  BeatClock c = {};
  const ArBeatSource b = arGetBeatSource(ignoreProLink);
  if (b.live == 0 || b.beatInBar < 1 || b.beatInBar > 4) return c;
  c.bpm           = b.bpm;
  c.beat          = b.beatInBar;
  c.beatPhase     = constrain(b.beatProgress, 0.0f, 1.0f);
  // The bar's phase comes from the PUBLISH layer, not from the beat
  // number: the publish layer carries the handoff correction, so the
  // light travels to the new grid instead of teleporting to it when the
  // deck arrives or leaves.  The beat NUMBER above is still the
  // source's - the deck's real downbeat is information, not a glitch.
  c.barPhase      = b.phaseBeats * 0.25f;
  c.barCount      = b.barCount;
  c.live          = 1;
  c.downbeatKnown = b.downbeatKnown;
  c.fromProLink   = b.fromProLink;
  c.beatCount     = b.beatCount;
  c.phraseOn      = b.phraseOn;
  // A FILL is a fill, whether the song's phrase says so or the board
  // invented it: the effect cannot tell the difference, and it should
  // not have to.
  c.phraseFill    = (b.phraseFill || b.fakeFillOn) ? 1 : 0;
  c.phraseKind    = b.phraseKind;
  return c;
}

// The phase of one cycle, 0..1.
//
// With a beat, the cycle is the MUSIC'S: a beat or a bar, as the caller
// asks, measured on the grid - so the pattern lands on the beat and
// repeats.  Without one, the cycle is the effect's own period, exactly as
// it was before the beat existed.
//
// The phase JUMPS when the beat arrives or leaves: the fallback sits on
// millis(), the music's sits on the grid.  It happens once, at the moment
// the rig locks to the music, and that is the moment you want it.
static float beatCyclePhase(const BeatClock& c, uint32_t fallbackPeriodMs, uint8_t beatsPerCycle) {
  if (c.live) {
    return (beatsPerCycle >= 4u) ? c.barPhase : c.beatPhase;
  }
  if (fallbackPeriodMs == 0) return 0.0f;
  return (float)(strip.now % fallbackPeriodMs) / (float)fallbackPeriodMs;
}

// The downbeat accent: 1.0 on the downbeat, falling to 0 over the decay.
//
// It is 0 whenever there is no beat, so an effect that ADDS it to its own
// output changes nothing at all when the audio is off.  The accent is a
// bonus, never a change of behaviour.
//
// The decay is in MILLISECONDS, not in beats, so the accent looks the same
// at 90 BPM and at 175.
static float downbeatAccent(const BeatClock& c, uint32_t decayMs = 300) {
  if (c.live == 0 || c.beat != 1) return 0.0f;
  const float bpm   = (c.bpm > 1.0f) ? c.bpm : 60.0f;
  const float age   = c.beatPhase * (60000.0f / bpm);
  if (age >= (float)decayMs) return 0.0f;
  return 1.0f - age / (float)decayMs;
}

// AI: below section was generated by an AI
// The downbeat's colour: slot 3, or the effect's own light while slot 3 is black, which is its default.
static uint32_t downbeatColour(uint32_t light) {
  return (SEGCOLOR(2) != BLACK) ? SEGCOLOR(2) : light;
}
// AI: end

// The PHRASE's position, 0..1 through the sixteen beats.
//
// The estimator's own sixteen-beat measure is the best answer when it is
// driving, because that measure is the one the user can move.  With a
// deck driving the position comes from the GRID the light is on instead:
// the bar it is in, and the beat in that bar.
//
// The deck's own beat counter is NOT what answers this.  That count is the
// deck's position in the song and it rides the status stream, which a real
// deck sends about once a second - so it jumps two or three beats at a
// time, and a sixteen-step phrase built on it skips about half its steps.
// The grid's phase runs free between the beat packets and is exact.
//
// And because the bar number is counted from the user's mark when the
// override is on, the phrase starts again on the beat the user marked - the
// same bar the light is in, so the two never disagree.
static float beatPhrasePhase(const BeatClock& c) {
  if (c.live == 0) return 0.0f;
  ArTempoFrame tf;
  if (!c.fromProLink && arCopyTempo(&tf) && tf.valid != 0 &&
      tf.beatInMeasure >= 1 && tf.beatInMeasure <= 16) {
    return ((float)(tf.beatInMeasure - 1u) + c.beatPhase) * 0.0625f;
  }
  // With a deck driving: sixteen beats is four bars, and the bar number
  // is the grid's own - so the phrase is smooth, and the user's mark
  // moves it.
  const uint32_t bar = c.barCount;
  return ((float)((bar % 4u) * 4u + (uint32_t)(c.beat - 1u)) + c.beatPhase) * 0.0625f;
}

// The grid's own quality and error: how well the music explains the
// running grid, and how far the grid is from the music in milliseconds.
//
// These come from the ESTIMATOR even when a deck is driving - the deck
// has no quality of its own, and the estimator is still measuring the
// same music.
static void beatGridQuality(float* quality, float* driftMs) {
  *quality = 0.0f;
  *driftMs = 0.0f;
  ArTempoFrame tf;
  if (arCopyTempo(&tf) && tf.valid != 0) {
    *quality = constrain(tf.quality, 0.0f, 1.0f);
    *driftMs = tf.driftMs;
  }
}


static um_data_t* getAudioData() {
  um_data_t *um_data;
  if (!UsermodManager::getUMData(&um_data, USERMOD_ID_AUDIOREACTIVE)) {
    // add support for no audio
    um_data = simulateSound(SEGMENT.soundSim);
  }
  return um_data;
}



/*
 * Beat-aware strobe with attack/decay envelopes.
 *
 *   REQUIRES the Pioneer ProLink v3 usermod to be enabled. There is NO
 *   default BPM — when ProLink is not streaming beat data, the segment
 *   goes to its off-color. The whole point of this effect is being locked
 *   to the live music; fabricating a 120 BPM when disconnected would make
 *   a half-loaded rig look "alive" when it isn't.
 *
 *   Slider[0] Flashes/Bar  = bucket 0..2 → 1, 2 or 4 flashes per bar
 *                            (capped at 4 — the "Quadrants" option cuts the
 *                            layout into one region per flash, and more than
 *                            four regions is not a sweep anyone can read)
 *   Slider[1] Attack       = 0   → instant 100% at the beat (no ramp-up before the flash)
 *                            255 → 50% ramp from 0% → 100% leading INTO the beat
 *   Slider[2] Decay        = 0   → instant 0% after the flash (single-frame peak)
 *                            255 → 50% ramp from 100% → 0% following the beat
 *
 *   Checkbox[1] Downbeat    = OFF → SEGCOLOR(0) for every flash, SEGCOLOR(1) in dark gap
 *                             ON  → SEGCOLOR(2) on beat 1 (downbeat) of every bar,
 *                                   SEGCOLOR(0) on beats 2/3/4, SEGCOLOR(1) in dark gap
 *                             (with Palette mode, SEGCOLOR(2) becomes palette[0])
 *
 *   Checkbox[2] Ignore Pro Link = OFF → the Pro Link deck's grid when a deck
 *                             is connected, the estimator's grid otherwise
 *                             ON  → always the estimator's grid
 *
 *   Checkbox[3] Quadrants   = OFF → the whole segment flashes at once
 *                             ON  → the layout is cut into as many vertical
 *                                   regions as there are flashes per bar - 1
 *                                   (all of it), 2 (halves) or 4 (quarters) -
 *                                   and each flash lights the NEXT region,
 *                                   left to right, so the flash sweeps across
 *                                   the wall and starts again at the left.
 *
 *   The regions are cut on the segment's own grid, so the number of columns
 *   per region follows the matrix: a 16-wide matrix gives four 4-column
 *   quarters, a 4-wide one gives four single columns.
 *
 *   Flash positions per bar (4/4 time, the user's confirmed pattern):
 *     1/bar  → 1 alternation, starts on the downbeat              (beat 1)
 *     2/bar  → 2 alternations                                     (beats 1, 3)
 *     4/bar  → 4 alternations                                     (beats 1, 2, 3, 4)
 *
 *   Beat 1 is ALWAYS a flash position, regardless of rate.
 *
 *   Envelope model — each subinterval [0, 1) is partitioned as:
 *
 *     0 ...decayDur | dark gap... | (1-attackDur) ... 1
 *     ramp 1→0      | intensity=0  | ramp 0→1
 *
 *   Invariants guaranteed by the floor/cap:
 *     - sum(attackDur + decayDur) ≤ 50% of subinterval → at least half
 *       the subinterval is guaranteed dark, so this stays strobe-like
 *       even with both sliders at max (no fade-across-subinterval).
 *     - decayDur is floored at ~3 frames (50 ms) so the 100% peak is
 *       always visible, even when both sliders are 0.
 *     - The flash boundary (withinTick = 0 = 1) is always at intensity 1.0
 *       because the attack ramp ENDS at 100% and the decay ramp BEGINS
 *       at 100% there. So the LED hits 100% exactly on-beat.
 *     - There is always a zero point somewhere in the subinterval.
 *
 *   The four corners:
 *     attack=0,  decay=0   → 50 ms peak at the beat (the floor), then dark
 *     attack=0,  decay=255 → instant 100%, then linear decay over 25%
 *     attack=255, decay=0  → dark gap 75%, then linear ramp into the beat
 *     attack=255, decay=255 → 25% up, peak at beat, 25% down (50% total)
 *
 *   Beat-anchor architecture — the source publishes TWO fields, and they
 *   come from the SAME clock, so a consumer that adds them lands on the
 *   beat:
 *     * `prolink_beat_public` — the bar position, 1..4, 1 = downbeat.
 *     * `prolink_beat_progress_public` — 0..1 through the current beat.
 *
 *   Both are in the SHIFTED grid: the ProLink usermod moves the deck's
 *   grid by its phase offset so that 0 is the beat the board HEARS rather
 *   than the beat the deck ANNOUNCES.  MEASURED, the deck's beat packet
 *   reaches the board ~40 ms after the audible beat, so without the shift
 *   the flash lands a frame and a half late.
 *
 *   The shift moves the bar position with the phase.  A raw position next
 *   to a shifted phase is a whole beat out for the length of the offset,
 *   and the downbeat colour lands on the wrong beat.
 *
 *   The estimator's own fields (`tf.beatInBar`, `tf.beatProgress`) are the
 *   same two quantities, from the same grid - the AudioReactive tracker's
 *   grid.  So the effect does not care which source it has.
 */
static uint8_t bpmStrobeFlashesPerBarFromSlider(uint8_t v) {
  // three monotonic buckets: 1, 2 or 4 flashes per bar.
  // Capped at 4 because the "Quadrants" option cuts the layout into one
  // region per flash - more than four regions is not a sweep anyone can
  // read, and a strobe faster than 8 Hz stops being a strobe anyway.
  //
  // The bucket edges are where they were with five buckets (51 and 102), so
  // a slider that was already at 4 flashes per bar stays there: the middle
  // of the scale is still 4.  The default for a new segment is 255, which is
  // 4 as well.
  if (v <  51) return 1;   // 0..50
  if (v < 102) return 2;   // 51..101
  return 4;                // 102..255
}


static void mode_bpm_strobe(void) {
  // ---- the beat source -------------------------------------------------
  //
  // ONE arbitration, in arGetBeatSource() (wled00/ar_publish.cpp): ProLink
  // first if it is there, the estimator second, and NEITHER when neither is
  // live.
  //
  // The ProLink usermod gets the tempo from a Pioneer deck's network
  // packets: it is a master clock, and it is exact. The AudioReactive
  // estimator gets it from the sound: it is a measurement, and it is only as
  // good as the music. So when a deck is connected the deck wins - and when
  // it is not, the estimate is better than nothing.
  //
  // What is NOT allowed is a fabricated rate. If neither source is live the
  // effect is inert, because the user wants the strobe locked to real music.
  //
  // The web GUI's tempo panel reads the same function, so the wall and the
  // screen cannot disagree about where the beat is.
  //
  // "Ignore Pro Link": ignore the deck and drive the effect from the
  // AudioReactive tempo model instead.
  //
  // It is a DEBUG switch, and it exists for one reason: to hear the two
  // tempo models on the same wall.  The deck's grid is exact and survives a
  // breakdown; the estimator is a measurement of the sound and does not.
  // With a deck connected the estimator is otherwise never heard at all.
  const ArBeatSource beat = arGetBeatSource(SEGMENT.check2);

  const float    srcBpm      = beat.bpm;          // beats per minute
  const uint8_t  srcBeat     = beat.beatInBar;    // 1..4, 1 = downbeat; 0 = unknown
  const float    srcProgress = beat.beatProgress; // 0..1 through the current beat
  const bool     srcLive     = (beat.live != 0);
  // The downbeat colour comes from the DECK, or from the USER.
  //
  // The estimator's OWN downbeat is not used, even when it believes it has
  // one.  The sound does not know where the bar starts: MEASURED over sixty
  // windows of real music, the bar profile's t-score sat ON its null in
  // forty-three per cent of them - chance - so there is nothing there to
  // find (audio_reactive.h).  The estimator's bar position also drifts
  // against the deck's, because its rate is a measurement and not a clock,
  // so it cannot be trusted to name the downbeat either.
  //
  // But the person at the board CAN name it: "the beat sounding now is beat
  // one" - the 'j' key, or the info pane's "set downbeat" button.  That is
  // not a measurement and it is not a guess; it is the user saying where the
  // bar starts, and the estimator's numbering is shifted to match it
  // (ar_tempo.h).  So a downbeat the user SET is as good as the deck's, and
  // the "Downbeat" option is honoured.
  const bool     srcDownbeat = (beat.downbeatKnown != 0);

  if (!srcLive) {
    SEGMENT.fill(SEGCOLOR(1));                             // off-color
    SEGENV.aux0 = 0;                                       // reset beat tracking so the
    SEGENV.aux1 = 0;                                       // counter restarts cleanly on reconnect
    return;
  }

  const uint8_t  flashesPerBar  = bpmStrobeFlashesPerBarFromSlider(SEGMENT.speed);
  const float    attackStrength = (float)SEGMENT.intensity / 255.0f;  // 0..1
  const float    decayStrength  = (float)SEGMENT.custom1   / 255.0f;  // 0..1
  const bool     downbeatColor  = SEGMENT.check1;                      // SEGCOLOR(2) on beat 1
  const bool     quadrantMode   = SEGMENT.check3;                      // sweep left to right

  // ---- Beat classification & phase ----
  // The source publishes the beat-in-measure (1..4, 1 = downbeat — the same
  // convention as the `#BEAT` macro at FX.cpp:7471) and the progress through
  // the current beat (0..1).
  //
  // `barBeat - 1` puts beat 1 at position 0, beat 2 at 1, ..., beat 4 at 3.
  // Adding beatProg (0..1) gives a continuous bar position in [0, 4) that
  // we map to the requested number of flashes per bar.
  const uint8_t  barBeat   = srcBeat;                                // 1..4, 1 = downbeat
  const float    beatProg  = srcProgress;
  const float    barPos    = (float)(barBeat - 1u) + beatProg;          // [0, 4)
  const float    subBarPos = barPos * ((float)flashesPerBar / 4.0f);     // [0, flashesPerBar)
  const uint16_t tickIdx   = (uint16_t)subBarPos;                        // which subinterval we're in
  const float    withinTick= subBarPos - (float)tickIdx;                 // [0, 1)

  // Subinterval length in ms — used to compute the absolute floor for the
  // flash window. Without a floor, very low BPMs + few flashes per bar
  // can collapse decayDur below one render frame, making the flash
  // invisible. The floor is a fixed 50 ms (~3 frames at 30 fps), which
  // keeps the flash visible at any reasonable BPM.
  //
  // maxDur caps each half of the envelope at 25% of the subinterval — so
  // with both sliders at 255, the flash window is 50% of the subinterval
  // and the dark gap is also 50%. This keeps "1/bar" strobes from
  // spanning half the bar (2 beats) with a single flash, which is more
  // "fade" than "strobe".
  float    bpm            = srcBpm;
  if (bpm < 60.0f) bpm = 60.0f;                                       // sane floor, same as prior impl
  const float subintervalMs = (60000.0f * 4.0f) / (bpm * (float)flashesPerBar);
  const float minFlashMs   = 50.0f;                                   // ~3 frames at 30 fps
  const float maxFlashMs   = 250.0f;                                  // ~7 frames at 30 fps
  const float minFlashPct  = minFlashMs / subintervalMs;               // expressed as a fraction of subinterval
  const float maxDur       = 0.25f;                                   // each slider caps at 25%

  // Floor the decay so the peak is at least ~3 frames wide. If the
  // subinterval is shorter than ~6 frames (i.e., minFlashPct >= maxDur),
  // the floor would push decayDur past 25% — clamp to maxDur instead so
  // attackDur stays valid.
  const float minFlashFloor = (minFlashPct < maxDur) ? minFlashPct : maxDur;
  // The cap: a rate that is wrong must not make the flash LONG.  The flash
  // is a fraction of the subinterval, and the subinterval is four beats over
  // the rate: at 60 BPM with one flash a bar that is four seconds, and a
  // quarter of it is a SECOND of light.  A confused tempo shows up as a
  // long flash, and a long flash reads as broken.  250 ms is about seven
  // frames at 30 fps - long enough to be seen, short enough to be a strobe.
  const float maxFlashPct  = maxFlashMs / subintervalMs;
  const float durCap       = (maxFlashPct < maxDur) ? maxFlashPct : maxDur;
  const float decayDur  = min(max(decayStrength  * maxDur, minFlashFloor), durCap);
  const float attackDur = min(attackStrength * maxDur, durCap);        // already ≤ maxDur

  float intensity;
  if (decayDur > 0.0f && withinTick < decayDur) {
    // Decay ramp — linear 100% → 0% over [0, decayDur).
    intensity = 1.0f - (withinTick / decayDur);
  } else if (attackDur > 0.0f && withinTick > 1.0f - attackDur) {
    // Attack ramp — linear 0% → 100% over (1 - attackDur, 1).
    intensity = (withinTick - (1.0f - attackDur)) / attackDur;
  } else {
    // Dark gap (or both sliders at 0 → decayDur is the floor only).
    intensity = 0.0f;
  }

  uint32_t peakColor;
  DEBUG_PRINTF("srcBeat: %d srcProgress: %0.3f tickIdx: %d subBarPos: %0.3f attackDur: %0.3f decayDur: %0.3f withinTick: %0.3f downbeatColor: %d downbeatKnown: %d intensity: %0.3f flashesPerBar: %d ", barBeat, beatProg, tickIdx, subBarPos, attackDur, decayDur, withinTick, downbeatColor, srcDownbeat, intensity, flashesPerBar);
  if (intensity == 0.0f) {
    peakColor = SEGCOLOR(1);
    DEBUG_PRINTLN("Color Picked: OFF");
  } else if (srcDownbeat && downbeatColor && tickIdx == 0 && subBarPos < decayDur) {
    peakColor = downbeatColour(SEGCOLOR(0));
    DEBUG_PRINTLN("Color Picked: DOWNBEAT");                           // 3rd color slot for the downbeat (beat 1 of bar)
  } else if (srcDownbeat && downbeatColor && tickIdx + 1 == flashesPerBar && withinTick >= 1.0f - attackDur) {
    peakColor = downbeatColour(SEGCOLOR(0));
    DEBUG_PRINTLN("Color Picked: DOWNBEAT");                           // 3rd color slot for the downbeat (beat 1 of bar)
  } else {
    peakColor = SEGCOLOR(0);                              // regular flash
    DEBUG_PRINTLN("Color Picked: BEAT");
  }

  // Blend peakColor toward SEGCOLOR(1) by (1 - intensity). At intensity 1,
  // peakColor is shown unmodified; at intensity 0, SEGCOLOR(1) (off).
  // color_blend(c1, c2, blend) leans c1→c2 as blend/255 increases; at 255 pure c2.
  const uint8_t  blendAmt   = (uint8_t)((1.0f - intensity) * 255.0f + 0.5f);
  const uint32_t fillColor  = color_blend(peakColor, SEGCOLOR(1), blendAmt);

  // ---- The regions (the "Quadrants" option) --------------------------------
  //
  // The layout is cut into as many vertical regions as there are flashes per
  // bar - 1 (all of it), 2 (halves) or 4 (quarters) - and each flash lights
  // the NEXT one, left to right, so the flash sweeps across the wall and
  // starts again at the left.  The regions are cut on the segment's own grid,
  // so the number of columns per region follows the matrix: a 16-wide matrix
  // gives four 4-column quarters, a 4-wide one gives four single columns.
  //
  // The 2D path draws with setPixelColorXY(), which is the segment's own
  // mapping: it knows the mirror, transpose and reverse flags, and it puts
  // the pixel where the matrix says it is.
  if (quadrantMode && flashesPerBar > 1) {
    // The flash PEAKS at the tick boundary: the last quarter of a tick is
    // the ramp UP into the next one, and the first quarter of the next tick
    // is the ramp DOWN from the peak at its start.  So a flash belongs to
    // the tick it peaks in - the same rule the downbeat colour already
    // follows.  Without it the rising half of a flash was drawn on one
    // region and the falling half on the next, and the light handed over
    // at the peak: a transition from light to light, not a flash.
    uint16_t flashTick = tickIdx;
    if (attackDur > 0.0f && withinTick > 1.0f - attackDur) {
      flashTick = (uint16_t)((tickIdx + 1) % flashesPerBar);
    }
    const uint16_t region = (uint16_t)(flashTick % flashesPerBar);
    if (SEGMENT.is2D()) {
      const uint16_t cols = SEGMENT.virtualWidth();
      const uint16_t rows = SEGMENT.virtualHeight();
      // Region r covers the columns [cols*r/N, cols*(r+1)/N).
      const uint16_t rStart = (uint16_t)(((uint32_t)cols * region) / flashesPerBar);
      const uint16_t rEnd   = (uint16_t)(((uint32_t)cols * (region + 1)) / flashesPerBar);
      for (uint16_t y = 0; y < rows; y++) {
        for (uint16_t x = 0; x < cols; x++) {
          SEGMENT.setPixelColorXY(x, y, (x >= rStart && x < rEnd) ? fillColor : SEGCOLOR(1));
        }
      }
    } else {
      // A strip, not a matrix: the same division along its length.
      for (uint32_t i = 0; i < SEGLEN; i++) {
        const uint16_t sec = (uint16_t)(((uint32_t)i * flashesPerBar) / SEGLEN);
        SEGMENT.setPixelColor((int)i, (sec == region) ? fillColor : SEGCOLOR(1));
      }
    }
  } else {
    for (uint32_t i = 0; i < SEGLEN; i++) {                            // uint32_t matches setPixelColor(uint32_t, uint32_t) unambiguously
      SEGMENT.setPixelColor((int)i, fillColor);
    }
  }

  return;
}

// The second group is the COLOUR-SLIDER labels - the effect's three colour
// slots: the flash, the off colour and the downbeat.  The third group is
// the palette list (none) and the fourth the default palette.
static const char _data_FX_MODE_PRO_LINK_STROBE[] PROGMEM = "Beat Strobe ☾🐺@Flashes per Bar,Attack,Decay,,,Downbeat,Ignore Pro Link,Quadrants;Flash,Off,Downbeat;;01;sx=255,ix=255,c1=255,o1=0,o2=0,o3=0";


// ---------------------------------------------------------------------------
// The beat counter.
//
// The beat-in-bar, made visible.  Four markers, one for each beat of the
// bar, and the one the music is on is lit while the other three sit at the
// off colour.  On a matrix they are four marks on a ring around the
// middle - a clock face - and on a strip they are four zones along it.
//
// This is the one effect that exists to SHOW the beat-in-bar, so it is the
// one place the downbeat matters: with the "Downbeat" option on, beat one
// is drawn in the third colour slot, and only when the downbeat is KNOWN -
// the deck's, or the one the user marked by hand.  When it is not known
// the four beats are four beats and nothing more.
//
// With no beat at all, the four markers are shown and NONE of them is lit.
// The instrument is there; it is shown as not tracking.  It is never shown
// as something it is not, and a rate is never invented.
//
//   Slider[0] Size     = the size of the lit marker: on a strip the length
//                        of the lit part of the zone, on a matrix the
//                        radius of the mark
//   Slider[1] Progress = the length of the progress bar that shrinks
//                        towards the beat; 0 = no progress bar
//   Checkbox[1] Downbeat = ON -> the downbeat is drawn in colour slot 3,
//                        unless that is black
//   Checkbox[2] Circle   = ON -> the markers sit on a ring around the
//                        middle of the canvas; OFF -> in the four corners
// ---------------------------------------------------------------------------
static uint32_t beatMarkerColour(bool isDownbeat, bool downbeatKnown, bool useDownbeat) {
  if (isDownbeat && useDownbeat && downbeatKnown) return downbeatColour(SEGCOLOR(0));
  return SEGCOLOR(0);
}

static void mode_beat_counter(void) {
  const BeatClock clk = beatClock();
  // The beat the music is on.  Zero when there is no beat: nothing is lit.
  const uint8_t beat = clk.live ? clk.beat : 0;
  const bool useDownbeat = SEGMENT.check1;
  const bool circle = SEGMENT.check2;
  // The size of the lit marker.  On a strip it is a length in pixels; on a
  // matrix it is scaled to the canvas.
  const uint8_t size = SEGMENT.speed;
  // The progress bar: it is full at the beat and shrinks away over it, so
  // the beat itself is the moment the bar is longest.
  const uint8_t progLen = SEGMENT.intensity;
  const float  progress = 1.0f - clk.beatPhase;   // 1 at the beat, 0 at the next

  if (!SEGMENT.is2D()) {
    // Four zones along the strip.  The zone of the current beat is lit
    // from its start, and the lit part SHRINKS over the beat, so it is
    // longest exactly on the beat.
    for (uint32_t i = 0; i < SEGLEN; i++) {
      const uint8_t zone = (uint8_t)((i * 4u) / SEGLEN);
      const uint32_t zStart = (uint32_t)(((uint32_t)zone * SEGLEN) / 4u);
      const uint32_t zEnd   = (uint32_t)(((uint32_t)(zone + 1u) * SEGLEN) / 4u);
      const uint8_t  b      = zone + 1u;
      uint32_t col = SEGCOLOR(1);
      if (b == beat) {
        uint32_t lit = zEnd - zStart;
        if (size > 0) {
          const uint32_t maxLit = (uint32_t)size * (zEnd - zStart) / 255u;
          if (maxLit > 0 && maxLit < lit) lit = maxLit;
        }
        lit = (uint32_t)((float)lit * progress);
        if (i < zStart + lit) {
          col = beatMarkerColour(b == 1, clk.downbeatKnown, useDownbeat);
        }
      }
      SEGMENT.setPixelColor((int)i, col);
    }
    return;
  }

  // ---- a matrix: four marks, on a ring or in the corners ----------------
  const uint16_t cols = SEGMENT.virtualWidth();
  const uint16_t rows = SEGMENT.virtualHeight();
  const int32_t  cx   = cols / 2;
  const int32_t  cy   = rows / 2;
  const int32_t  rad  = (int32_t)((float)min((uint32_t)cols, (uint32_t)rows) * 0.32f);
  const int32_t  mark = (int32_t)(((uint32_t)size * (uint32_t)min((uint32_t)cols, (uint32_t)rows)) / 1020u);
  // The four directions: beat one at the top, then clockwise, so the
  // markers read as a clock face.
  static const int8_t dx[4] = { 0, 1, 0, -1};
  static const int8_t dy[4] = {-1, 0, 1, 0};

  // A clock face needs a canvas with the HEIGHT for it.  A bar that is
  // two rows tall has not - and worse, a ring on it would collapse every
  // marker onto the same pixel - so on a canvas too short for the ring
  // the four markers are laid out along the WIDTH instead, one in each
  // quarter of the strip.  It is the same reading, and it works on any
  // bar.
  const bool ring = circle && (rows >= 4) && (rad >= 1);

  // The canvas starts again from the off colour, so a mark that moves
  // leaves nothing behind it.
  SEGMENT.fill(SEGCOLOR(1));

  // Where the marker for a beat is.
  auto markerAt = [&](uint8_t b, int32_t* mx, int32_t* my) {
    if (ring) {
      *mx = cx + dx[b - 1] * rad;
      *my = cy + dy[b - 1] * rad;
    } else if (circle) {
      // The strip layout: one marker in each quarter of the width.
      *mx = (int32_t)(((uint32_t)(b - 1u) * (uint32_t)cols) / 4u) + (int32_t)(cols / 8u);
      *my = 0;
    } else {
      *mx = (dx[b - 1] < 0) ? mark : (int32_t)cols - 1 - mark;
      *my = (dy[b - 1] < 0) ? mark : (int32_t)rows - 1 - mark;
      if (dx[b - 1] == 0) *mx = cx;
      if (dy[b - 1] == 0) *my = cy;
    }
    if (*mx < 0) *mx = 0; if (*mx >= (int32_t)cols) *mx = cols - 1;
    if (*my < 0) *my = 0; if (*my >= (int32_t)rows) *my = rows - 1;
  };

  // The OFF marks go down first and the LIT one goes down LAST.  On a
  // small canvas two markers can share a pixel, and the one that is lit
  // must not be painted over by one that is not.
  for (uint8_t b = 1; b <= 4; b++) {
    if (b == beat) continue;
    int32_t mx, my;
    markerAt(b, &mx, &my);
    if (mark > 0) SEGMENT.fillCircle(mx, my, mark, SEGCOLOR(1), false);
    else          SEGMENT.setPixelColorXY((int)mx, (int)my, SEGCOLOR(1));
  }
  if (beat != 0) {
    int32_t mx, my;
    markerAt(beat, &mx, &my);
    const uint32_t col = beatMarkerColour(beat == 1, clk.downbeatKnown, useDownbeat);
    if (mark > 0) SEGMENT.fillCircle(mx, my, mark, col, false);
    else          SEGMENT.setPixelColorXY((int)mx, (int)my, col);
  }

  // The progress: a disc at the middle that is full at the beat and
  // shrinks away over it.
  if (progLen > 0 && beat != 0) {
    const int32_t pr = (int32_t)(((uint32_t)(rad > 1 ? rad - 1 : 0) * (uint32_t)progLen * (uint32_t)(progress * 255.0f)) / 65025u);
    if (pr > 0) {
      SEGMENT.fillCircle(cx, cy, pr, beatMarkerColour(beat == 1, clk.downbeatKnown, useDownbeat), false);
    }
  }

  return;
}
static const char _data_FX_MODE_BEAT_COUNTER[] PROGMEM = "Beat Counter ☾🐺@Size,Progress,,,,Downbeat,Circle;Beat,Off,Downbeat;;12;sx=128,ix=96,c1=255,o1=1,o2=1";


// ---------------------------------------------------------------------------
// The phrase.
//
// Sixteen steps to the phrase - four bars of four beats - and the step the
// music is on is lit while the other fifteen sit at the off colour.
//
// The step comes from the estimator's own SIXTEEN-beat measure when it is
// driving, because that measure is the one the user can move: the tracker's
// measure is the sixteen beats it has counted, and its start can be set by
// hand.  With a deck driving there is no such measure, so the position is
// counted here - a bar is four beats, and the phrase is four bars.
//
// With no beat at all, the sixteen markers are shown and NONE of them is
// lit.  The instrument is there; it is shown as not tracking.
// ---------------------------------------------------------------------------
static void mode_phrase(void) {
  const BeatClock clk = beatClock();

  // The step, 0..15, or 0xFF when there is no beat at all.  The position
  // comes from the shared helper, so the Phrase and the Phrase Mover are
  // always on the same sixteen beats.
  uint8_t step = 0xFF;
  if (clk.live) {
    const float phrase = beatPhrasePhase(clk);
    const int32_t st = (int32_t)(phrase * 16.0f);
    step = (uint8_t)((st < 0) ? 0 : ((st > 15) ? 15 : st));
  }

  const uint8_t size = SEGMENT.speed;
  const uint8_t progLen = SEGMENT.intensity;
  const float  progress = 1.0f - clk.beatPhase;

  if (!SEGMENT.is2D()) {
    // Sixteen zones along the strip.
    for (uint32_t i = 0; i < SEGLEN; i++) {
      const uint8_t z = (uint8_t)((i * 16u) / SEGLEN);
      const uint32_t zStart = (uint32_t)(((uint32_t)z * SEGLEN) / 16u);
      const uint32_t zEnd   = (uint32_t)(((uint32_t)(z + 1u) * SEGLEN) / 16u);
      uint32_t col = SEGCOLOR(1);
      if (z == step) {
        uint32_t lit = zEnd - zStart;
        if (size > 0) {
          const uint32_t maxLit = (uint32_t)size * (zEnd - zStart) / 255u;
          if (maxLit > 0 && maxLit < lit) lit = maxLit;
        }
        lit = (uint32_t)((float)lit * progress);
        if (i < zStart + lit) col = SEGCOLOR(0);
      }
      SEGMENT.setPixelColor((int)i, col);
    }
    return;
  }

  // ---- a matrix: sixteen marks on a ring --------------------------------
  const uint16_t cols = SEGMENT.virtualWidth();
  const uint16_t rows = SEGMENT.virtualHeight();
  const int32_t  cx   = cols / 2;
  const int32_t  cy   = rows / 2;
  const int32_t  rad  = (int32_t)((float)min((uint32_t)cols, (uint32_t)rows) * 0.36f);
  const int32_t  mark = (int32_t)(((uint32_t)size * (uint32_t)min((uint32_t)cols, (uint32_t)rows)) / 2040u);

  // A ring of sixteen needs a canvas with the HEIGHT for it, or the
  // marks land on each other.  A bar that is two rows tall has not, so
  // there the sixteen marks are laid out along the WIDTH instead, one in
  // each sixteenth of the strip.  It is the same reading, and it works on
  // any bar.
  const bool ring = (rad >= 8);

  // The canvas starts again from the off colour, so a mark that moves
  // leaves nothing behind it.
  SEGMENT.fill(SEGCOLOR(1));

  // Where the mark for a step is.  Sixteen marks around the circle, the
  // first at the top.  The angle is in the 16-bit phase the integer sine
  // works in, so there is no float trigonometry in a frame that runs
  // thirty times a second.
  auto markAt = [&](uint8_t st, int32_t* mx, int32_t* my) {
    if (ring) {
      const int32_t  deg = -90 + (int32_t)st * 360 / 16;
      const uint16_t th  = (uint16_t)(((uint32_t)(deg + 360) * 65536u) / 360u);
      *mx = cx + (((int32_t)cos16_t(th) * rad) >> 15);
      *my = cy + (((int32_t)sin16_t(th) * rad) >> 15);
    } else {
      // The strip layout: one mark in each sixteenth of the width.
      *mx = (int32_t)(((uint32_t)st * (uint32_t)cols) / 16u);
      *my = 0;
    }
    if (*mx < 0) *mx = 0; if (*mx >= (int32_t)cols) *mx = cols - 1;
    if (*my < 0) *my = 0; if (*my >= (int32_t)rows) *my = rows - 1;
  };

  // The OFF marks go down first and the LIT one goes down LAST.  On a
  // small canvas two steps can share a pixel, and the one that is lit
  // must not be painted over by one that is not.
  for (uint8_t st = 0; st < 16; st++) {
    if (st == step) continue;
    int32_t mx, my;
    markAt(st, &mx, &my);
    if (mark > 0) SEGMENT.fillCircle(mx, my, mark, SEGCOLOR(1), false);
    else          SEGMENT.setPixelColorXY((int)mx, (int)my, SEGCOLOR(1));
  }
  if (step != 0xFF) {
    int32_t mx, my;
    markAt(step, &mx, &my);
    if (mark > 0) SEGMENT.fillCircle(mx, my, mark, SEGCOLOR(0), false);
    else          SEGMENT.setPixelColorXY((int)mx, (int)my, SEGCOLOR(0));
  }

  // The progress: a disc at the middle that is full at the beat.
  if (progLen > 0 && step != 0xFF) {
    const int32_t pr = (int32_t)(((uint32_t)(rad > 1 ? rad - 1 : 0) * (uint32_t)progLen * (uint32_t)(progress * 255.0f)) / 65025u);
    if (pr > 0) SEGMENT.fillCircle(cx, cy, pr, SEGCOLOR(0), false);
  }

  return;
}
static const char _data_FX_MODE_PHRASE[] PROGMEM = "Phrase ☾🐺@Size,Progress,,,;Step,Off,;12;sx=64,ix=96,c1=255";


// ---------------------------------------------------------------------------
// The movers.
//
// The flash effects answer "when is the beat".  These answer "WHERE in
// the beat" - and the answer is a POSITION, not a trigger, so the light
// travels instead of blinking.
//
// The bar's phase is continuous: it is where in the bar the music is, from
// 0 at the downbeat to 1 just before the next one.  Put a light at that
// position and it crosses the strip exactly once per bar, arriving on the
// downbeat.  Nothing about that needs a flash.
//
// These are STRIP effects drawn through setPixelColorXY, so a segment
// that is set up as a "fake 2D" - a matrix that is really a strip - runs
// the strip along its first row, and the segment's own mirror, reverse
// and transpose apply to it, the way they do to any other 2D effect.
//
//   Bar Mover      the light's position is the BAR's phase: one pass per
//                  bar, and it arrives on the downbeat
//   Beat Wave      the whole strip undulates on a curve whose period is
//                  the beat - a pulse that never falls to zero
//   Tracker        the same motion, but it shows the grid's QUALITY: the
//                  trail is tight when the music explains the grid and
//                  loose when it does not, and the light slides with the
//                  grid's own measured error
//   Phrase Mover   the same, on the sixteen-beat phrase instead of the bar
// ---------------------------------------------------------------------------

// A colour at a weight: the light's colour dimmed towards BLACK.
//
// And towards BLACK, not towards the off colour: with a palette on, the
// colour SLOTS belong to the palette, so fading towards a slot fades
// towards a palette colour - and a white light came out yellow because
// of it.  Black is the only thing that is always black.
static uint32_t beatFade(uint32_t c, float w) {
  if (w <= 0.0f) return 0x000000u;
  if (w >= 1.0f) return c;
  return color_blend(c, 0x000000u, (uint16_t)((1.0f - w) * 255.0f));
}

// Where a strip effect draws: along the segment's WIDTH on its first row.
//
// On a strip that is the whole strip.  On a matrix it is the first row,
// which is what a strip on a matrix is for.
static inline uint16_t beatRowLength(void) {
  return SEGMENT.is2D() ? SEGMENT.virtualWidth() : (uint16_t)SEGLEN;
}

static inline void beatRowPut(uint32_t i, uint32_t c) {
  if (SEGMENT.is2D()) SEGMENT.setPixelColorXY((int)i, 0, c);
  else              SEGMENT.setPixelColor((int)i, c);
}

/*
 * Bar Mover.
 *
 * The light's position IS the bar's phase.  One pass per bar, and it
 * arrives on the downbeat - so the strip shows, continuously, where in
 * the bar the music is.
 *
 *   Slider[0] Trail     = the length of the tail behind the light, in
 *                          pixels; 0 = the light alone
 *   Checkbox[1] Round   = ON -> the light goes there and back, a
 *                          pendulum, one swing per bar; OFF -> one way
 *   Checkbox[2] Downbeat = ON -> the light is the third colour when the
 *                          bar's first beat is the one it is on
 *   Checkbox[3] Steps   = ON -> the position is quantised to the four
 *                          beats, so it steps instead of gliding
 */
static void mode_bar_mover(void) {
  const BeatClock clk = beatClock();
  const uint16_t n = beatRowLength();
  if (n < 2) { mode_static(); return; }

  const uint16_t trail = (uint16_t)map(SEGMENT.speed, 0, 255, 1, n);
  const bool     round = SEGMENT.check1;
  const bool     downbeatCol = SEGMENT.check2;
  const bool     steps = SEGMENT.check3;

  // The position along the strip, 0..1.
  float pos = clk.live ? clk.barPhase : beatCyclePhase(clk, 4000u, 4u);
  if (round) {
    // There and back: the light goes out at one end and comes back.
    pos = 1.0f - fabsf(2.0f * pos - 1.0f);
  }
  if (steps && clk.live) {
    // On the beat, not between it.
    pos = (float)(clk.beat - 1u) * 0.25f;
  }

  const uint32_t col = (downbeatCol && clk.live && clk.beat == 1)
      ? downbeatColour(SEGCOLOR(0)) : SEGCOLOR(0);

  SEGMENT.fill(SEGCOLOR(1));

  // The head, in pixels.
  const float head = pos * (float)n;
  const int32_t i0 = (int32_t)head;
  const float   fr = head - (float)i0;

  for (uint32_t i = 0; i < n; i++) {
    // How far behind the head this pixel is.  It has to be BEHIND: a
    // pixel in front of the head is not part of the tail, and letting it
    // in would light everything from the head to the end of the strip.
    float d = head - (float)i;      // no wrap: a sweep stops at the edge
    float w = 0.0f;
    if (d >= 0.0f && d < (float)trail) {
      w = 1.0f - d / (float)trail;
      w = w * w;              // a softer tail
    }
    // The head itself is split between the two pixels it is between.
    if ((int32_t)i == i0) w = max(w, 1.0f - fr);
    if ((int32_t)i == i0 + 1) w = max(w, fr);
    beatRowPut(i, beatFade(col, w));
  }
  return;
}
static const char _data_FX_MODE_BAR_MOVER[] PROGMEM = "Bar Mover ☾🐺@Trail,,,,,Round,Downbeat,Steps;Light,Off,Downbeat;;1;sx=96,ix=0,c1=255,o1=0,o2=1,o3=0";


/*
 * Beat Wave.
 *
 * The whole strip undulates on a curve whose period is the beat.  It is
 * a WAVE and not a flash: it never falls to zero, so there is always
 * light, and the crest is where the beat is.
 *
 *   Slider[0] Width     = the crest's width, as a fraction of the strip
 *   Slider[1] Sharp     = how sharp the crest is; 0 = a smooth sine,
 *                          255 = a tight pulse
 *   Checkbox[1] Travel  = ON -> a crest travels along the strip, one pass
 *                          per beat; OFF -> the whole strip undulates
 *                          together
 *   Checkbox[2] Bar     = ON -> one pass per BAR instead of per beat
 */
static void mode_beat_wave(void) {
  const BeatClock clk = beatClock();
  const uint16_t n = beatRowLength();
  if (n < 2) { mode_static(); return; }

  const float width = mapf(SEGMENT.speed, 0, 255, 0.03f, 1.0f);
  const float sharp = mapf(SEGMENT.intensity, 0, 255, 0.0f, 1.0f);
  const bool  travel = SEGMENT.check1;
  const bool  perBar  = SEGMENT.check2;

  // The phase the wave runs at: the beat's, or the bar's.
  float phase = 0.0f;
  if (clk.live) phase = perBar ? clk.barPhase : clk.beatPhase;
  else          phase = beatCyclePhase(clk, 4000u, perBar ? 4u : 1u);

  SEGMENT.fill(SEGCOLOR(1));

  const float wdt = max(0.02f, width);
  for (uint32_t i = 0; i < n; i++) {
    float u;
    if (travel) {
      // A crest TRAVELLING along the strip: the distance from it, in
      // phase units, and the crest is at the position the phase says.
      float d = phase - (float)i / (float)n;
      if (d < -1.0f) d += 1.0f;
      if (d >  1.0f) d -= 1.0f;
      u = 1.0f - fabsf(d) / wdt;
      if (u < 0.0f) u = 0.0f;
      u = u * u * (3.0f - 2.0f * u);
    } else {
      // The whole strip undulates TOGETHER: a cosine of the phase, so it
      // is at its brightest on the beat and at its dimmest half a beat
      // later, and it never falls to nothing.  The sharp setting pulls it
      // towards a pulse instead.
      const float wave = 0.5f + 0.5f * cosf(2.0f * 3.14159265f * phase);
      float pulse = 1.0f - phase / wdt;
      if (pulse < 0.0f) pulse = 0.0f;
      pulse = pulse * pulse * (3.0f - 2.0f * pulse);
      u = wave + (pulse - wave) * sharp;
    }
    beatRowPut(i, beatFade(SEGCOLOR(0), u));
  }
  return;
}
static const char _data_FX_MODE_BEAT_WAVE[] PROGMEM = "Beat Wave ☾🐺@Width,Sharp,,,,Travel,Bar;Wave,Off,;1;sx=64,ix=32,c1=255,o1=1,o2=0";


/*
 * Tracker.
 *
 * The Bar Mover's motion, but it shows the grid's QUALITY.
 *
 * When the music explains the running grid the trail is long and tight;
 * when it does not - a breakdown, a rubato, a change of tempo - the trail
 * is short and ragged.  And the light slides with the grid's own MEASURED
 * error, so a grid that is slipping shows a light that is slipping.
 *
 * This is the only thing on the wall that shows the tracker working, or
 * losing it.  The quality is the ESTIMATOR's, because a deck has no
 * quality of its own.
 *
 *   Slider[0] Trail     = the trail's length at full quality
 *   Slider[1] Drift     = how much of the grid's error is shown, as a
 *                          fraction of the beat
 *   Checkbox[1] Colour  = ON -> the colour shows the quality too
 *   Checkbox[2] Wobble  = ON -> the light wobbles as the quality falls
 */
static void mode_tracker(void) {
  const BeatClock clk = beatClock();
  const uint16_t n = beatRowLength();
  if (n < 2) { mode_static(); return; }

  float quality = 0.0f, driftMs = 0.0f;
  beatGridQuality(&quality, &driftMs);

  const uint16_t trailMax = (uint16_t)map(SEGMENT.speed, 0, 255, 1, n);
  const float    driftAmt = mapf(SEGMENT.intensity, 0, 255, 0.0f, 1.0f);
  const bool     colourByQuality = SEGMENT.check1;
  const bool     wobble = SEGMENT.check2;

  float pos = clk.live ? clk.barPhase : beatCyclePhase(clk, 4000u, 4u);

  // The grid's own error, as a fraction of the beat: a late grid shows a
  // late light.
  if (clk.live && driftAmt > 0.0f) {
    const float beatMs = 60000.0f / ((clk.bpm > 1.0f) ? clk.bpm : 60.0f);
    pos += (driftMs / beatMs) * driftAmt;
    pos -= floorf(pos);
  }
  // The wobble: the light shakes as the grid gets worse.
  if (wobble && clk.live) {
    const float shake = (1.0f - quality) * 0.08f;
    pos += shake * sinf((float)strip.now * 0.02f);
    pos -= floorf(pos);
  }

  // The trail: long and tight when the grid is good.
  const uint16_t trail = (uint16_t)max(1.0f, (float)trailMax * (0.25f + 0.75f * quality));

  uint32_t col = SEGCOLOR(0);
  if (colourByQuality) {
    // The quality reads as a ramp along the strip's palette.
    col = SEGMENT.color_from_palette((uint8_t)(quality * 255.0f), false, PALETTE_SOLID_WRAP, 0);
  }

  SEGMENT.fill(SEGCOLOR(1));

  const float head = pos * (float)n;
  const int32_t i0 = (int32_t)head;
  const float   fr = head - (float)i0;

  for (uint32_t i = 0; i < n; i++) {
    float d = head - (float)i;      // no wrap: a sweep stops at the edge
    float w = 0.0f;
    if (d >= 0.0f && d < (float)trail) {
      w = 1.0f - d / (float)trail;
      // A good grid gives a smooth tail; a bad one a ragged one.
      const float soft = 0.25f + 0.75f * quality;
      w = (w * w) + (w - w * w) * soft;
    }
    if ((int32_t)i == i0) w = max(w, 1.0f - fr);
    if ((int32_t)i == i0 + 1) w = max(w, fr);
    beatRowPut(i, beatFade(col, w));
  }
  return;
}
static const char _data_FX_MODE_TRACKER[] PROGMEM = "Tracker ☾🐺@Trail,Drift,,,,Colour,Wobble;Light,Off,;1;sx=96,ix=0,c1=255,o1=0,o2=1";


/*
 * Phrase Mover.
 *
 * The Bar Mover on the sixteen-beat phrase: one pass per phrase, four
 * bars long, instead of one per bar.  It is the long ruler - the strip
 * shows where in the sixteen the music is.
 *
 *   Slider[0] Trail     = the length of the tail behind the light
 *   Checkbox[1] Bars    = ON -> one pass per bar instead of per phrase
 *   Checkbox[2] Downbeat = ON -> the light is the third colour on the
 *                          downbeat
 */
static void mode_phrase_mover(void) {
  const BeatClock clk = beatClock();
  const uint16_t n = beatRowLength();
  if (n < 2) { mode_static(); return; }

  const uint16_t trail = (uint16_t)map(SEGMENT.speed, 0, 255, 1, n);
  const bool perBar = SEGMENT.check1;
  const bool downbeatCol = SEGMENT.check2;

  float pos;
  if (!clk.live) {
    pos = beatCyclePhase(clk, 4000u, 4u);
  } else if (perBar) {
    pos = clk.barPhase;
  } else {
    pos = beatPhrasePhase(clk);
  }

  const uint32_t col = (downbeatCol && clk.live && clk.beat == 1)
      ? downbeatColour(SEGCOLOR(0)) : SEGCOLOR(0);

  SEGMENT.fill(SEGCOLOR(1));

  const float head = pos * (float)n;
  const int32_t i0 = (int32_t)head;
  const float   fr = head - (float)i0;

  for (uint32_t i = 0; i < n; i++) {
    float d = head - (float)i;      // no wrap: a sweep stops at the edge
    float w = 0.0f;
    if (d >= 0.0f && d < (float)trail) {
      w = 1.0f - d / (float)trail;
      w = w * w;
    }
    if ((int32_t)i == i0) w = max(w, 1.0f - fr);
    if ((int32_t)i == i0 + 1) w = max(w, fr);
    beatRowPut(i, beatFade(col, w));
  }
  return;
}
static const char _data_FX_MODE_PHRASE_MOVER[] PROGMEM = "Phrase Mover ☾🐺@Trail,,,,,Bars,Downbeat;Light,Off,Downbeat;;1;sx=96,ix=0,c1=255,o1=0,o2=1";


/*
 * Beat Sweep.
 *
 * The MOVEMENT is a sweep: the light goes LEFT to RIGHT across one bar
 * and RIGHT to LEFT across the next, and round again.  Two bars out and
 * two bars back is a movement that reads as a sweep rather than a jump,
 * and it is in time with the music because the bar is the music's.
 *
 * The AUDIO is on the strip at the same time.  The sixteen display
 * bands - the ones the analyser draws, not the thirty-one third-octave
 * bands this build publishes separately - are laid along the strip as a
 * ribbon, and the light sweeps over them.
 *
 * The sub-effect slider picks ONE of thirty-two, and it is two choices
 * at once:
 *
 *   the LAYER (the high three bits) - what the strip shows of the
 *   audio, and it is the FIRST layer that is the INVERSE: the plain
 *   background, with only the moving light reacting to the music
 *     0  the INVERSE: the background is the BG colour and nothing is
 *        drawn on it but the light
 *     1  the sixteen bands as a RIBBON along the strip
 *     2  the same, MIRRORED about the middle
 *     3  the same as STEPS: one flat block per band
 *
 *   the COLOUR (the low three bits) - where the light's colour comes
 * from:
 *     0  the palette at the band under the light
 *     1  the palette at the DOMINANT FREQUENCY
 *     2  the palette at the volume
 *     3  the palette at the band's own value
 *     4  the palette at the light's position
 *     5  the palette at the DOMINANT BAND
 *     6  fixed, the first colour slot
 *     7  fixed, the second colour slot
 *
 * So the slider's FIRST position is the inverse: a plain BG with the
 * light taking the colour of the band it is over.
 *
 *   Slider[0] Fallback speed = the sweep's period when there is no beat
 *   Slider[1] Sensitivity   = how deep the audio's ribbon goes
 *   Slider[2] Glow          = the width of the light's falloff
 *   Slider[3] Tail          = the length of the tail behind the light
 *   Slider[4] Effect        = 0..31: the layer and the colour mapping
 *   Checkbox[1] Trail       = the tail behind the light
 *   Checkbox[2] Peak        = a mark at the dominant band
 *   Checkbox[3] Downbeat    = the third colour on the downbeat
 */
static void mode_beat_sweep(void) {
  const BeatClock clk = beatClock();
  const uint16_t n = beatRowLength();
  if (n < 2) { mode_static(); return; }

  // ---- the audio --------------------------------------------------------
  // The SIXTEEN display bands - the ones the analyser draws - not the
  // thirty-one third-octave bands this build publishes separately.
  um_data_t *um_data = getAudioData();
  uint8_t fftResult[NUM_GEQ_CHANNELS] = {0};
  float volume = 0.0f, majorPeak = 0.0f, agc = 0.0f;
  uint8_t onset = 0;
  if (um_data && um_data->u_data != nullptr) {
    memcpy(fftResult, um_data->u_data[2], sizeof(fftResult));
    volume = *(float*)um_data->u_data[0];
    majorPeak = *(float*)um_data->u_data[4];
    onset = *(uint8_t*)um_data->u_data[3];
    agc = *(float*)um_data->u_data[10];
  }

  // The lowest of the sixteen is the PRESSURE POINT: the bass, and the
  // thing that says how hard the music is pushing.
  const float bass   = (float)fftResult[0] / 255.0f;
  const float treble = (float)fftResult[NUM_GEQ_CHANNELS - 1] / 255.0f;
  const float level  = constrain(volume / 255.0f, 0.0f, 1.0f);
  // The AGC's gain: how hard the input is being pushed.  It goes the
  // OTHER way from the level, because the gain comes down when the music
  // gets loud.
  const float pressure = constrain(agc / 255.0f, 0.0f, 1.0f);

  int peakBand = 0;
  uint8_t peakVal = 0;
  for (int i = 0; i < NUM_GEQ_CHANNELS; i++) {
    if (fftResult[i] > peakVal) { peakVal = fftResult[i]; peakBand = i; }
  }
  const float peakLevel = (float)peakVal / 255.0f;

  // The grid's own quality: how well the music explains the running grid.
  float quality = 0.0f;
  {
    ArTempoFrame tfq;
    if (arCopyTempo(&tfq) && tfq.valid != 0) quality = constrain(tfq.quality, 0.0f, 1.0f);
  }

  // The band's value at a pixel, interpolated between the two bands it
  // falls between.
  auto bandAt = [&](uint16_t x) -> float {
    const float f = ((float)x + 0.5f) * (float)NUM_GEQ_CHANNELS / (float)n - 0.5f;
    const int i0 = (int)f;
    const float fr = f - (float)i0;
    const int a = fftResult[constrain(i0, 0, NUM_GEQ_CHANNELS - 1)];
    const int b = fftResult[constrain(i0 + 1, 0, NUM_GEQ_CHANNELS - 1)];
    return ((float)a + ((float)b - (float)a) * fr) / 255.0f;
  };

  // ---- the movement -----------------------------------------------------
  // The BAR is the GRID's bar, not one of this effect's own.
  //
  // The effect used to count its own bars, and that gave it a life of its
  // own: marking the downbeat restarts the master tempo's beat counter,
  // and the effect carried on counting from wherever it had got to.  So
  // its bars were not the music's bars, and the cycle through the
  // thirty-two was anchored to nothing the user could see - it just
  // lined up with the first beat of the bar and went on its own way.
  //
  // Now the bar comes from the grid, so the effect is where the music
  // is: mark the downbeat and the count restarts, and the effect
  // restarts with it - the cycle starts again on the marked beat, and it
  // is aligned to the measure.
  //
  // The bar comes from the PUBLISH layer's grid - the same grid the
  // light's own position runs on - and NOT from the master's beat counter.
  // With a deck driving, that counter is the deck's position in the song,
  // and it rides the status stream, which is not the beat rate: its bar
  // boundary can be a beat away from the phase's.  A sweep that turned
  // round when the COUNTER said the bar turned round reversed in the
  // middle of the bar, and a sub-effect that changed then changed in the
  // middle of the bar too.
  const uint32_t bar = clk.barCount;

  // ---- the cycle --------------------------------------------------------
  // With the cycle on, the sub-effect changes on every few BARS - sixteen
  // beats at four - so all thirty-two can be watched over a few minutes.
  //
  // WHICH one it changes to is a SHUFFLE, not a walk through them in
  // order.  It used to count: one, two, three, and round again - and that
  // is a list, not a cycle.  A lot of these sub-effects are near
  // neighbours of each other, so the wall kept showing the same sort of
  // thing over and over.  Now the next one is uniform over the other
  // thirty-one and never the same one twice running.
  //
  // The FIRST SLIDER is the cycle: zero for off, and then the number of
  // BARS each sub-effect is shown for.  It is one control because it is
  // one thing - how often the sub-effect changes - and it is what the
  // fallback speed used to be, which this effect does not need: a
  // thirty-two-in-one effect can assume it has a beat.
  //
  // The sub-effect it is showing lives in the TOP BYTE of SEGENV.aux1,
  // which is otherwise free, so the slider is not fought over: the
  // slider is what you choose, and the cycle is what is running.
  const uint8_t cycleBars = (uint8_t)map(SEGMENT.speed, 0, 255, 0, 8);
  const bool cycle = (cycleBars > 0);
  uint8_t sub = SEGMENT.custom3;
  if (cycle) {
    const uint8_t lastSub = (uint8_t)((SEGENV.aux1 >> 8) & 31u);
    if (clk.live) {
      // The SLOT comes from the grid's bar number, so the change lands on
      // the bar boundaries - and the mark moves it with them.
      //
      // WHICH sub-effect is a different matter: it is a RANDOM one, and
      // never the same one twice running.  The offset is one to
      // thirty-one, so the walk always MOVES: the next sub-effect is
      // never the one on the wall now.
      //
      // The slot is kept in SIXTEEN BITS, the width it is stored in.  A
      // bar number past 65535 - about a day and a half at 124 BPM with a
      // one-bar cycle - would be truncated on the way in and then never
      // match the comparison, so the cycle would shuffle on every frame.
      const uint16_t slot = (uint16_t)(bar / cycleBars);
      if (slot != SEGENV.aux0) {
        const uint8_t offset = (uint8_t)(1u + (hw_random8() % 31u));
        sub = (uint8_t)((lastSub + offset) & 31u);
        SEGENV.aux0 = slot;
      } else {
        sub = lastSub;
      }
    } else {
      // No beat: hold the last one, rather than jumping back to the
      // slider's.
      sub = lastSub;
    }
    SEGENV.aux1 = (uint16_t)((SEGENV.aux1 & 0x00FF) | ((uint16_t)sub << 8));
  }

  // The movement: a LOOP (left to right, left to right, and the light
  // wraps off the end and back on) or a BOUNCE (left to right to left to
  // right, and the light stops at the edges).
  //
  // The wrap belongs to the LOOP.  A bounce must NOT paint the far end
  // of the bar - the light has to stop at the edge - so the two are not
  // just a different shape, they are a different rule about wrapping.
  const bool loopMode = SEGMENT.check2;
  // A pass is one BEAT or one BAR.  The light crosses the strip in a pass
  // and turns round at the end of it, so a bounce is two passes.
  //
  // A FILL is one beat a pass, whatever the checkbox says: a fill is four
  // beats of something happening, and the sweep that runs on the bar would
  // cross the strip once in all of it.  The checkbox is the user's own
  // choice, and it comes back when the fill is over.
  const bool perBeat = SEGMENT.check3 || (clk.live && clk.phraseFill);

  float pos;
  int dir;
  if (clk.live) {
    if (perBeat) {
      // One beat a pass: beats one and three go right, two and four go
      // left, so the bounce is a beat long.
      if (clk.beat & 1) { pos = clk.beatPhase;         dir = 1;  }
      else              { pos = 1.0f - clk.beatPhase; dir = -1; }
    } else {
      const float bp = clk.barPhase;                 // 0..1 through this bar
      if (loopMode) { pos = bp;         dir = 1;  }  // always one way, wrapping
      else if (bar & 1u) { pos = 1.0f - bp; dir = -1; }  // this bar: right to left
      else          { pos = bp;         dir = 1;  }  // this bar: left to right
    }
    if (loopMode) {
      // The loop always goes the same way and wraps.
      pos = perBeat ? clk.beatPhase : clk.barPhase;
      dir = 1;
    }
  } else {
    // No beat to lock to.  This is a thirty-two-in-one effect and it
    // assumes it has a beat, so the light simply waits at the end of the
    // strip rather than inventing a rate.
    pos = 0.0f;
    dir = 1;
  }

  // The sixteen-step phrase's position, 0..1.
  //
  // It comes from the SHARED helper, so the Phrase and the Phrase Mover
  // are always on the same sixteen beats - and so this effect's phrase is
  // the one the user can move with the downbeat button.
  const float phrasePhase = beatPhrasePhase(clk);

  // ---- what the sub-effect says -----------------------------------------
  // layer        what the strip shows
  //   0 nothing   1 the ribbon   2 the ribbon mirrored   3 the steps
  //   4 the bass blob   5 the peak line   6 the rail
  // colourSrc    where the light's colour comes from
  //   0 the band under it  1 the dominant frequency  2 the volume
  //   3 the band's value   4 its position   5 the dominant band
  //   6 fixed, the first slot   7 fixed, the second   8 the bass
  // intensitySrc what sets the light's brightness
  //   0 full   1 the bass   2 the band under it   3 the volume
  //   4 the onset   5 the beat's phase   6 the grid's quality   7 the peak
  //   8 the AGC's pressure
  // glowSrc      what sets the light's width
  //   0 the slider   1 the bass   2 the level   3 the peak
  // tailSrc      what sets the tail's length
  //   0 the slider   1 the level
  // movement     how the sweep behaves
  //   0 the bar-locked sweep   1 stepped   2 narrow   3 leaning
  // extra        what else is drawn
  //   0 nothing   1 the downbeat flash   2 the peak spot   3 the drift
  //   4 the comet's colours
  uint8_t layer = 0, colourSrc = 6, intensitySrc = 0, glowSrc = 0;
  uint8_t tailSrc = 0, movement = 0, extra = 0;

  switch (sub) {
    // --- the bass, the pressure point -----------------------------------
    case 0:  intensitySrc = 1; colourSrc = 6; break;              // Bass glow
    case 1:  colourSrc = 8; break;                                // Bass colour
    case 2:  glowSrc = 1; colourSrc = 6; break;                   // Bass width
    case 3:  layer = 4; colourSrc = 6; break;                     // Bass line
    // --- the peak, the dominant frequency -------------------------------
    case 4:  colourSrc = 1; break;                                // Peak colour
    case 5:  extra = 2; colourSrc = 6; break;                     // Peak spot
    case 6:  intensitySrc = 7; colourSrc = 6; break;              // Peak glow
    case 7:  layer = 5; colourSrc = 6; break;                     // Peak line
    // --- the level and the onsets ---------------------------------------
    case 8:  intensitySrc = 4; colourSrc = 6; break;              // Onset flash
    case 9:  intensitySrc = 3; colourSrc = 6; break;              // Level glow
    case 10: tailSrc = 1; colourSrc = 6; break;                   // Level tail
    case 11: layer = 6; intensitySrc = 3; colourSrc = 6; break;   // Breathe
    // --- the strip --------------------------------------------------------
    case 12: layer = 1; colourSrc = 6; break;                     // Ribbon
    case 13: layer = 0; colourSrc = 0; intensitySrc = 1; glowSrc = 1; break;  // Inverse: the bass pumps it
    case 14: layer = 2; colourSrc = 6; break;                     // Mirror
    case 15: layer = 3; colourSrc = 6; break;                     // Steps
    // --- the sweep --------------------------------------------------------
    case 16: movement = 1; colourSrc = 6; break;                 // Stepped
    case 17: movement = 2; colourSrc = 6; break;                 // Narrow
    case 18: glowSrc = 2; colourSrc = 6; break;                  // Wide
    case 19: movement = 3; colourSrc = 6; break;                 // Lean
    // --- the tempo --------------------------------------------------------
    case 20: extra = 1; colourSrc = 6; break;                    // Downbeat
    case 21: intensitySrc = 5; colourSrc = 6; break;              // Swell
    case 22: extra = 6; colourSrc = 6; break;                    // Phrase
    case 23: extra = 3; colourSrc = 6; break;                    // Drift
    // --- the colour -------------------------------------------------------
    case 24: colourSrc = 6; intensitySrc = 2; break;              // One colour
    case 25: colourSrc = 0; break;                                // Under
    case 26: colourSrc = 1; break;                                // Frequency
    case 27: colourSrc = 2; break;                                // Level
    // --- the composites ---------------------------------------------------
    case 28: layer = 1; colourSrc = 0; intensitySrc = 1; break;   // Full
    case 29: layer = 1; colourSrc = 6; extra = 4; break;          // Comet
    case 30: layer = 6; colourSrc = 0; break;                     // Rail
    default:  layer = 0; colourSrc = 6; intensitySrc = 8; break;  // Pressure
  }

  const float sens    = mapf(SEGMENT.intensity, 0, 255, 0.05f, 1.0f);
  // The WIDTH is the light and its tail together - a comet's head and its
  // tail are one thing - so the tail is twice the glow.
  const float glowMin = mapf(SEGMENT.custom1, 0, 255, 0.6f, (float)n * 0.25f);
  int   tailMax = (int)(glowMin * 2.0f);
  if (tailMax > n) tailMax = n;
  // The HUE.  A palette takes the colour slots away from the user - the
  // GUI shows the palette in the colour picker - so a simple hue picker
  // is the easy way to say what colour the light is.
  const uint8_t hue = SEGMENT.custom2;
  const bool  trail      = SEGMENT.check1;

  // ---- the light's brightness ------------------------------------------
  float bright = 1.0f;
  switch (intensitySrc) {
    case 1:  bright = bass; break;
    case 2:  bright = bandAt((uint16_t)constrain((int)(pos * (float)n), 0, (int)n - 1)); break;
    case 3:  bright = level; break;
    case 4:  bright = onset ? 1.0f : 0.0f; break;
    case 5:  bright = 0.5f + 0.5f * cosf(2.0f * 3.14159265f * clk.beatPhase); break;
    case 6:  bright = 0.35f + 0.65f * quality; break;
    case 7:  bright = peakLevel; break;
    case 8:  bright = pressure; break;
    default:  bright = 1.0f; break;
  }
  bright = 0.15f + 0.85f * constrain(bright, 0.0f, 1.0f);

  // ---- the light's width ------------------------------------------------
  float glow = glowMin;
  if (glowSrc == 1) glow = 0.8f + bass * (float)n * 0.25f;
  else if (glowSrc == 2) glow = 0.8f + level * (float)n * 0.25f;
  else if (glowSrc == 3) glow = 0.8f + peakLevel * (float)n * 0.25f;
  if (movement == 2) glow = 0.6f;                    // Narrow

  // ---- the tail ---------------------------------------------------------
  int tailLen = trail ? tailMax : 0;
  if (tailSrc == 1) tailLen = trail ? (int)((float)tailMax * (0.25f + 0.75f * level)) : 0;

  // ---- the movement -----------------------------------------------------
  if (movement == 3) {
    // Leaning: the direction follows the music - right when the treble is
    // the loudest thing, left when the bass is.  The difference has to be
    // worth something, or the sweep jitters on every frame.  It is a
    // LOOP, so it wraps.
    if (treble - bass > 0.20f)      { dir = 1; }
    else if (bass - treble > 0.20f) { dir = -1; pos = 1.0f - pos; }
  }
  if (movement == 1) {
    // Stepped: the light jumps from pixel to pixel.
    pos = (float)((int)(pos * (float)n)) / (float)n;
  }

  // ---- the drift --------------------------------------------------------
  if (extra == 3 && clk.live) {
    // The grid's own measured error: a slipping grid shows a slipping
    // light.
    const float beatMs = 60000.0f / ((clk.bpm > 1.0f) ? clk.bpm : 60.0f);
    ArTempoFrame tf;
    if (arCopyTempo(&tf) && tf.valid != 0) {
      pos += (tf.driftMs / beatMs) * 0.5f;
      pos -= floorf(pos);
    }
  }

  const float headF = pos * (float)n;
  const int   headX = (int)headF;

  // ---- the light's colour ------------------------------------------------
  const float bandHere = bandAt((uint16_t)constrain(headX, 0, (int)n - 1));
  uint32_t col = SEGCOLOR(0);
  bool whiteLight = false;      // the hue is at 255: the light is WHITE
  switch (colourSrc) {
    case 0:  col = SEGMENT.color_from_palette((uint8_t)(bandHere * 255.0f), false, PALETTE_SOLID_WRAP, 0); break;
    case 1:  col = SEGMENT.color_from_palette((uint8_t)constrain(mapf(logf(max(20.0f, majorPeak)), 4.6f, 9.06f, 0, 255), 0, 255), false, PALETTE_SOLID_WRAP, 0); break;
    case 2:  col = SEGMENT.color_from_palette((uint8_t)(level * 255.0f), false, PALETTE_SOLID_WRAP, 0); break;
    case 3:  col = SEGMENT.color_from_palette((uint8_t)(bandHere * 255.0f), false, PALETTE_SOLID_WRAP, 0); break;
    case 4:  col = SEGMENT.color_from_palette((uint8_t)(headF * 255.0f / (float)n), false, PALETTE_SOLID_WRAP, 0); break;
    case 5:  col = SEGMENT.color_from_palette((uint8_t)(peakBand * 16), false, PALETTE_SOLID_WRAP, 0); break;
    case 6:
      // The HUE picker: zero is AUTO - the colour comes from the band
      // under the light - and 255 is WHITE, because a hue wheel has no
      // white on it and white is worth having.
      if (hue == 0) {
        col = SEGMENT.color_from_palette((uint8_t)(bandHere * 255.0f), false, PALETTE_SOLID_WRAP, 0);
      } else if (hue == 255) {
        // White.  0x00FEFEFE and not 0x00FFFFFF, because the liveview
        // PREVIEW drops the all-ones colour and shows nothing at all for
        // it - the strip itself shows white perfectly well, so the
        // preview is the thing that is wrong, and 254 buys a preview
        // that agrees with the bar.
        col = 0x00FEFEFEu;
        whiteLight = true;
      } else {
        col = SEGMENT.color_wheel(hue);
      }
      break;
    case 7:  col = SEGCOLOR(0); break;
    case 8:  col = SEGMENT.color_from_palette((uint8_t)(bass * 255.0f), false, PALETTE_SOLID_WRAP, 0); break;
    default: col = SEGMENT.color_wheel(hue); break;
  }
  if (extra == 6) {
    // The phrase: the colour walks the sixteen steps.
    col = SEGMENT.color_from_palette((uint8_t)(phrasePhase * 255.0f), false, PALETTE_SOLID_WRAP, 0);
  }

  SEGMENT.fill(SEGCOLOR(1));

  // ---- the strip --------------------------------------------------------
  if (layer == 1 || layer == 2 || layer == 3) {
    // The ribbon, smoothed across the bands and over time, so it FLOWS
    // instead of flickering.
    if (!SEGENV.allocateData(n)) { mode_static(); return; }
    uint8_t *ribbon = (uint8_t*)SEGENV.data;
    for (uint16_t x = 0; x < n; x++) {
      const uint16_t src = (layer == 2) ? (uint16_t)(n - 1 - x) : x;
      const int centre = (int)(((float)src + 0.5f) * (float)NUM_GEQ_CHANNELS / (float)n - 0.5f);
      float v;
      if (layer == 3) {
        // Steps: one flat block per band.
        v = (float)fftResult[constrain(centre, 0, NUM_GEQ_CHANNELS - 1)] / 255.0f;
      } else {
        float sum = 0.0f;
        int cnt = 0;
        for (int k = -1; k <= 1; k++) {
          const int b = centre + k;
          if (b < 0 || b >= NUM_GEQ_CHANNELS) continue;
          sum += (float)fftResult[b];
          cnt++;
        }
        v = cnt ? (sum / (float)cnt) / 255.0f : 0.0f;
      }
      ribbon[x] = (uint8_t)(((uint32_t)ribbon[x] * 3u + (uint32_t)(v * 255.0f)) / 4u);
      const uint32_t ribCol = SEGMENT.color_from_palette(
          (uint8_t)(constrain(centre, 0, NUM_GEQ_CHANNELS - 1) * 16), false, PALETTE_SOLID_WRAP, 0);
      beatRowPut(x, beatFade(ribCol, sens * 0.55f * ((float)ribbon[x] / 255.0f)));
    }
  }

  if (layer == 4) {
    // The bass blob: the lowest band, drawn as a soft patch at the low
    // end of the strip, its width and its brightness the bass.  It is
    // MIRRORED at the high end as well, so the meter reads from BOTH ends
    // and the strip is symmetric.
    const uint16_t w = (uint16_t)max(1.0f, bass * (float)n * 0.4f);
    for (uint16_t x = 0; x < w; x++) {
      const float f = sens * bass * (1.0f - (float)x / (float)w);
      beatRowPut(x, beatFade(col, f));
      beatRowPut((uint32_t)(n - 1 - x), beatFade(col, f));
    }
  }

  if (layer == 6) {
    // The rail: the whole strip lit at the level, under the light.
    for (uint16_t x = 0; x < n; x++) {
      beatRowPut(x, beatFade(col, sens * level * 0.35f));
    }
  }

  if (layer == 5 && peakVal > 8) {
    // The peak line: a mark on the ribbon at the band that is loudest.
    const uint16_t px = (uint16_t)(((uint32_t)peakBand * n) / NUM_GEQ_CHANNELS + n / (2u * NUM_GEQ_CHANNELS));
    beatRowPut((uint32_t)constrain((int)px, 0, (int)n - 1), beatFade(col, 0.75f));
  }

  // ---- the downbeat flash ------------------------------------------------
  if (extra == 1 && clk.live && clk.beat == 1 && clk.beatPhase < 0.18f) {
    // The whole strip flashes on the downbeat.  It is measured against
    // the beat's own phase, so it needs no timer of its own and it
    // scales with the music.
    const float f = 1.0f - clk.beatPhase / 0.18f;
    for (uint16_t x = 0; x < n; x++) beatRowPut(x, beatFade(downbeatColour(col), f * 0.55f));
  }

  // ---- the light, and the tail behind it --------------------------------
  //
  // NOTHING WRAPS.  The head's glow stops at the edge of the strip and
  // the tail ends there too: a sweep that goes back and forth must not
  // paint the far end of the bar.  Wrapping is for things that LOOP.
  // A LOOP wraps: the light's glow and its tail carry on past the end of
  // the strip and come back on at the other end, because a loop goes off
  // the edge and on again.  A BOUNCE does not: it stops at the edge.
  const bool wrapMode = loopMode || (movement == 3);
  for (uint16_t x = 0; x < n; x++) {
    float d = (float)x - headF;
    if (wrapMode) {
      // The short way round.
      if (d > (float)n * 0.5f) d -= (float)n;
      if (d < -(float)n * 0.5f) d += (float)n;
    }
    float w = 0.0f;
    const float dd = fabsf(d);
    if (dd <= glow) {
      w = (1.0f - dd / glow);
      w = w * w * (3.0f - 2.0f * w);       // a smooth falloff
      w *= bright;
    }
    // The tail: behind the light, the way it came.
    if (tailLen > 0) {
      const float along = (dir > 0) ? -d : d;
      if (along > 0.0f && along <= (float)tailLen) {
        float tw = 1.0f - along / (float)tailLen;
        tw = tw * tw * 0.6f * bright;      // dimmer than the head
        if (tw > w) w = tw;
      }
    }
    if (w > 0.0f) {
      uint32_t c = col;
      if (extra == 4) {
        // The comet: the tail is coloured by the band it passed over.
        const float b = bandAt(x);
        c = SEGMENT.color_from_palette((uint8_t)(b * 255.0f), false, PALETTE_SOLID_WRAP, 0);
      }
      // The WHITE light is drawn as the literal, with no fade towards
      // anything: a palette owns the colour slots, and anything that
      // fades towards one comes out the colour of the palette.
      if (whiteLight && w > 0.7f) beatRowPut(x, 0x00FEFEFEu);
      else beatRowPut(x, beatFade(c, w));
    }
  }

  // ---- the peak spot: a second light on the dominant band ---------------
  if (extra == 2 && peakVal > 8) {
    const uint16_t px = (uint16_t)(((uint32_t)peakBand * n) / NUM_GEQ_CHANNELS + n / (2u * NUM_GEQ_CHANNELS));
    const int32_t p = (int32_t)constrain((int)px, 0, (int)n - 1);
    for (int k = -1; k <= 1; k++) {
      const int32_t q = p + k;
      if (q < 0 || q >= (int)n) continue;
      beatRowPut((uint32_t)q, beatFade(SEGCOLOR(0), (k == 0) ? 0.9f : 0.4f));
    }
  }

  return;
}
static const char _data_FX_MODE_BEAT_SWEEP[] PROGMEM = "Beat Sweep ☾🐺@Cycle,Sensitivity,Width,Hue,Effect,Trail,Loop,Beat;Light,BG,Downbeat;;1v;sx=128,ix=128,c1=96,c2=0,c3=12,o1=1,o2=0,o3=0,pal=11";
// ---- troyhacks: end --------------------------------------------------------

// AI: below section was generated by an AI
// Called once from the usermod's setup(). The IDs are assigned by the core (255 = next free).
void arRegisterBeatEffects() {
  strip.addEffect(255, &mode_bpm_strobe,   _data_FX_MODE_PRO_LINK_STROBE);
  strip.addEffect(255, &mode_beat_counter, _data_FX_MODE_BEAT_COUNTER);
  strip.addEffect(255, &mode_phrase,       _data_FX_MODE_PHRASE);
  strip.addEffect(255, &mode_bar_mover,    _data_FX_MODE_BAR_MOVER);
  strip.addEffect(255, &mode_beat_wave,    _data_FX_MODE_BEAT_WAVE);
  strip.addEffect(255, &mode_tracker,      _data_FX_MODE_TRACKER);
  strip.addEffect(255, &mode_phrase_mover, _data_FX_MODE_PHRASE_MOVER);
  strip.addEffect(255, &mode_beat_sweep,   _data_FX_MODE_BEAT_SWEEP);
}
// AI: end
