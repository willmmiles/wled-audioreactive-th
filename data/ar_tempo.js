// The main page's tempo panel and the AudioReactive pane's toggles, from troyhacks' WLED-MM
// branch (wled00/data/index.js, HEAD e6c20ca2). The functions are his.
// tempoCmd() is changed to use HTTP only; the exports and the mounting at the end are new.

// The AudioReactive pane's TOGGLES.
//
// A toggle has to read as a toggle: the click changes the state and the
// button says what the state IS - straight away, without waiting for the
// pane to come back from the board.  So the button's own text is changed
// here, at the click, and the request goes out behind it.
//
// The request still goes through requestJson, so when the board answers the
// pane is refreshed with the truth - but the change is already on the
// screen, and the button is not waiting for a round trip to say so.
function arToggle(btn, txtOn, txtOff, isOn, cmdOn, cmdOff)
{
	btn.innerHTML = isOn ? txtOff : txtOn;
	requestJson({AudioReactive: isOn ? cmdOff : cmdOn});
}

// The TEMPO panel.
//
// The board pushes a compact tempo frame to the clients that asked for it
// ({"tempo":true}), as fast as its own main loop manages - on a board with
// this many LEDs on it, about 14 Hz. The numbers come from the board's ONE
// arbitration between the deck and the estimator - the same function the
// beat-strobe effect reads - so the panel and the wall cannot disagree
// about where the beat is.
//
// The panel says three things: where the beat is (the four boxes), how
// fast it is (the BPM), and where the beat comes from (the badge). The
// three buttons are the controls: lock the grid, mark the downbeat, and
// move the grid back onto the music.
var tempo = {bpm:0, beat:0, prog:0, live:0, lock:0, db:0, dbset:0, dbo:0, plink:0, drift:0, sid:0};
var tempoAt = 0;      // when the last frame arrived, on the page's clock
var tempoBox = -1;    // the box that is filling right now

function tempoShow(id, on)
{
	var el = gId(id);
	if (el) el.style.display = on ? "" : "none";
}

// Set one box's fill, but only when it has actually changed: the fill is a
// custom property, and every change costs a style recalculation.
function tempoBoxFill(i, f)
{
	var b = document.getElementsByClassName('tbox')[i];
	if (!b) return;
	if (b.style.getPropertyValue('--f') !== String(f))
		b.style.setProperty('--f', f);
}

function tempoUpdate(t)
{
	tempo = t;
	tempoAt = performance.now();
	var live = !!t.live;
	var proLink = !!t.plink;
	// WHICH source: a Pioneer over Pro DJ Link, a Denon over StageLinq, or
	// Ableton Live over Link.  They are told apart because only one of them
	// knows the song's phrase - StageLinq and Link have no phrase
	// structure at all.
	var sid = t.sid | 0;
	var srcName = "INTERNAL";
	if (sid === 1) srcName = "PRO LINK";
	else if (sid === 2) srcName = "STAGE LINQ";
	else if (sid === 3) srcName = "ABLETON LINK";
	else if (sid === 4) srcName = "NETWORK";   // another board's beat, over MoonModules sync
	var boxes = document.getElementsByClassName('tbox');
	var cur = live ? Math.min(3, Math.max(0, (t.beat|0) - 1)) : -1;
	tempoBox = cur;

	// The BOXES: the beats already passed in this bar are white, the one
	// we are in fills as the beat goes on, and the ones still to come are
	// dark grey.
	for (var i = 0; i < boxes.length; i++) {
		var f = 0;
		if (cur >= 0) {
			if (i < cur) f = 1;
			else if (i === cur) f = Math.max(0, Math.min(1, Number(t.prog)));
		}
		tempoBoxFill(i, f);
		// The downbeat is beat one - but only when it is KNOWN at all:
		// the deck's, or the one the user marked by hand.
		var isDb = !!t.db && i === 0;
		if (boxes[i].classList.contains('db') !== isDb)
			boxes[i].classList.toggle('db', isDb);
	}

	// The rate.
	gId('tempoBpm').textContent = live ? Number(t.bpm).toFixed(1) : '--.-';

	// The DRIFT: only while the grid is LOCKED, because that is the only
	// time it is the number worth reading - it is then the distance
	// between the frozen grid and the music.
	//
	// When the grid is not locked there is nothing to read, so the readout
	// is HIDDEN rather than left empty - an empty readout still took up
	// its width in the row, and left a gap in the panel.
	var drift = gId('tempoDrift');
	var locked = !!t.lock;
	if (live && locked) {
		var d = Number(t.drift);
		drift.textContent = (d < 0 ? "-" : "+") + Math.abs(d).toFixed(1) + "%";
		drift.style.display = "";
	} else {
		drift.textContent = "";
		drift.style.display = "none";
	}

	// Where the beat comes from.
	gId('tempoMode').textContent = srcName;

	// The CONTROLS. In ProLink the deck IS the clock: there is nothing to
	// lock, nothing to mark and nothing to correct, so the buttons go.
	//
	// Otherwise they are ALWAYS there. Not only while the beat is live: the
	// estimator can be silent - no signal, or the board is receiving from
	// another one - and a control that disappears when there is nothing to
	// hear is a control that cannot be set up before the music starts. The
	// board decides what a press means; the page only shows the state.
	tempoShow('tempoLock', !proLink);
	// The downbeat's MARK is there even with a deck connected: the deck
	// numbers the beats, and the user can override it by ear.
	// AI: not with another board's beat: its sender places the downbeat.
	tempoShow('tempoDown', sid !== 4);
	// The SONG'S PHRASE is only there with a PIONEER deck: only that deck
	// knows the song's structure - it reads the phrase table off the CDJ's
	// USB.  A Denon over StageLinq has no phrase at all - there is no
	// Phrase state path and the Engine beatgrid holds only beat markers -
	// and Ableton's Link carries a tempo and a phase, never a structure.
	// So for those two the checkbox is hidden rather than offered and
	// ignored.
	tempoShow('tempoPhrase', proLink && sid === 1);
	// The CORRECT button is the exception: there is nothing to correct
	// until the grid has been LOCKED to the music, so it appears with the
	// lock and disappears with it.
	tempoShow('tempoCorr', !proLink && locked);
	// AI: the fills of a received beat are its sender's, so there is nothing to fake here.
	tempoShow('tempoFills', sid !== 4);
	gId('tempoLock').classList.toggle('on', locked);
	// The phrase's checkbox: the board's own state, and the FILL lights up
	// while the music is in one.
	var sp = gId('tempoPhrase');
	if (sp) {
		var box = sp.querySelector('input');
		if (box && box.checked !== !!t.sp) box.checked = !!t.sp;
		sp.classList.toggle('on', !!t.sp);
		sp.classList.toggle('fill', !!t.fill);
		sp.title = t.fill ? "The song's phrase - in a FILL" : "Take the downbeat from the song's phrase";
	}
	// The FAKE FILLS: the board's own state, and the FILL lights up while
	// the music is in one the board invented.
	//
	// A deck that knows the song says where its fills are.  The other
	// sources know nothing at all, so this is the board making one up: the
	// last bar of a four-bar measure, a quarter of the time.
	var sf = gId('tempoFills');
	if (sf) {
		var fbox = sf.querySelector('input');
		if (fbox && fbox.checked !== !!t.ff) fbox.checked = !!t.ff;
		sf.classList.toggle('on', !!t.ff);
		sf.classList.toggle('fill', !!t.ffon);
		sf.title = t.ffon ? "A FAKE fill - the board invented it" : "Fake a fill on the last bar of a four-bar measure";
	}
	// The downbeat's MARK is a state only with a deck.  With the
	// estimator the button is one-shot: it always marks the beat that is
	// sounding, and it never lights up, because there is nothing to turn
	// off - the mark is simply where the user said the bar starts.
	//
	// With a deck it IS a toggle: the deck's numbering is the live one,
	// and the mark OVERRIDES it, so the button lights up while the
	// override is on and goes out when the mark is taken back.
	gId('tempoDown').classList.toggle('on', !!proLink && !!t.dbo);
}

// The FILL, smooth.
//
// The board pushes the beat at whatever rate its own main loop manages, and
// on a board with 57600 LEDs on it that is about 14 Hz - so the box would
// step six times in a beat. The beat IS a clock though, so the box is filled
// from the board's progress plus the time that has passed since the frame
// arrived, at the display's own rate. The frame corrects it when it lands;
// between frames the sweep is the clock's own.
//
// This is only the picture. The lock, the drift and the downbeat are the
// board's numbers, and they are exact.
function tempoTick(now)
{
	requestAnimationFrame(tempoTick);
	if (!tempo.live || tempoBox < 0 || !(tempo.bpm > 0)) return;
	var beatMs = 60000 / tempo.bpm;
	var f = Number(tempo.prog) + (now - tempoAt) / beatMs;
	if (f > 1) f = 1;
	if (f < 0) f = 0;
	tempoBoxFill(tempoBox, f);
}
requestAnimationFrame(tempoTick);

// The tempo commands.
//
// They are answered by the board's TEMPO frame - the lock, the downbeat
// and the drift are all in it - so they go out WITHOUT asking for the
// interface state back. Asking for it brings the whole state back, and
// the page rebuilds all of it: the segment view alone is half a second,
// so a button that only moves the beat freezes the GUI for half a
// second. The board's answer to these is an acknowledgement, which
// carries nothing to draw.
function tempoCmd(cmd)
{
	// WLED 0.17: always the HTTP path. A command sent over the socket is answered there with
	// {"success":true}, which the core page would read as a state; /json/state answers the
	// fetch alone.
	fetch(getURL('/json/state'), {
		method: "POST",
		headers: {"Content-type": "application/json; charset=UTF-8"},
		body: JSON.stringify(cmd)
	}).then(r => r.json()).catch(() => showErrorToast());
}

// Lock the grid, or let it move again.
//
// The board's answer comes back in the next tempo frame, so the button
// never guesses: it is lit from what the board last said.
function tempoLock()
{
	tempoCmd({AudioReactive: tempo.lock ? {unlockTempo:true} : {lockTempo:true}});
}

// Mark the beat that is sounding NOW as beat one.
//
// It depends on where the beat comes from.
//
// WITH THE ESTIMATOR it is ONE-SHOT.  The board's own beat numbering is
// only a convention - it cannot know where the bar starts - so the mark
// simply says where the bar starts, and the beat and the sixteen-beat
// measure are numbered from there.  There is nothing to turn off, so the
// button never lights up: pressing it again marks the beat that is
// sounding NOW, which is what "reset the beat and the measure" means.
//
// WITH A DECK it is a TOGGLE.  The deck's numbering is the live one, so
// the mark OVERRIDES it: the deck's beat one, two, three and four are
// still used, but the one the user marked is the downbeat - an offset
// from the deck's packets and nothing else.  The button lights up while
// the override is on, and pressing it again goes back to the deck's own
// numbering.
function tempoDown()
{
	if (tempo.plink && tempo.dbo) {
		// The downbeat is overridden.  If it is the SONG's PHRASE that is
		// overriding it, then that is what the button turns off - the
		// phrase is the source's own, so the user cannot mark over it.
		if (tempo.sp) {
			tempoCmd({AudioReactive: {songPhrase: false}});
		} else {
			tempoCmd({AudioReactive: {clearDownbeat:true}});
		}
	} else {
		tempoCmd({AudioReactive: {setDownbeat:true}});
	}
}

// The SONG'S PHRASE.
//
// With a deck connected, the deck knows the song's structure - the
// chorus, the fill - and the board does not.  With this on, the phrase's
// START is the downbeat: the bar the music is in starts there, and the
// counters run from it.
//
// It is a SETTING and not an action, so it is posted like one and the
// board's answer comes back in the tempo frame.
function tempoSongPhrase(on)
{
	tempoCmd({AudioReactive: {songPhrase: on}});
}

// The FAKE FILLS.
//
// A deck that knows the song says where its fills are - the phrase packet
// carries a fill flag and the beat the fill starts on.  StageLinq, Ableton
// Link and the sound itself know nothing, so the board can invent one: the
// last bar of a four-bar measure, a quarter of the time.
//
// It is a SETTING, posted like one, and the board's answer comes back in
// the tempo frame.
function tempoFakeFill(on)
{
	tempoCmd({AudioReactive: {fakeFill: on}});
}

// Move the grid onto the music. The RATE is not touched, so a locked
// clock stays locked at the tempo the user chose.
function tempoCorrect()
{
	tempoCmd({AudioReactive: {syncTempo:true}});
}

// AI: below section was generated by an AI
// The build wraps this file in WLED.module("ar-th", function(WLED) {...}), so the functions above
// are local to it. The panel's markup and the board's Info rows call them by name.
window.arToggle = arToggle;
window.tempoLock = tempoLock;
window.tempoDown = tempoDown;
window.tempoCorrect = tempoCorrect;
window.tempoSongPhrase = tempoSongPhrase;
window.tempoFakeFill = tempoFakeFill;

// The panel goes at the top of the Effects tab (troyhacks put it in the title bar, which has no slot).
// It shows while the board says the tempo tracker runs, or while tempo frames arrive: a board that
// follows another board's beat sends them without running a tracker.
var PANEL_HOLD_MS = 3000;
var tempoOn = false;
var panel = WLED.slot('effects', {top: true});
panel.appendChild(WLED.tpl('panel'));
function panelShow()
{
	var fed = tempoAt > 0 && performance.now() - tempoAt < PANEL_HOLD_MS;
	panel.style.display = (tempoOn || fed) ? "" : "none";
}
panelShow();
setInterval(panelShow, 1000);
WLED.onMessage('tempo', function (t) { tempoUpdate(t); panelShow(); });
WLED.on('state', function (s) {
	var ar = s && s.AudioReactive;
	tempoOn = !!(ar && ar.tempo_on);
	panelShow();
});
// AI: end
