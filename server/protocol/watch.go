package protocol

import "errors"

// Battle watching (0x43). While you battle, your game sends a small frame of
// the battle's state (who's out, HP, what happened) once per turn. The server
// passes it on, unchanged, to everyone else in your room, adding who sent it.
// Their games show it in a live battle card if they chose to watch you.
//
//	C→S  frame bytes (at most MaxWatchBytes)
//	S→C  player_id u16, frame bytes
//
// The server doesn't read the frame; its layout belongs to the game
// (src/coop/watch.cpp).
const MsgWatchFrame MsgType = 0x43

// MaxWatchBytes caps one frame (a whole party copy fits).
const MaxWatchBytes = 4000

// Watch frame kinds the server keeps (byte 1 of a frame; byte 0 is the
// game's frame version), so someone who starts watching mid-battle gets the
// battle from its start: 3 start (replaces what was kept), 5 and 6 the two
// parties (replace), 4 record bytes (appended, in order).
const (
	WatchKindStart  = 3
	WatchKindRecord = 4
	WatchKindParty  = 5
	WatchKindFoe    = 6
)

// MaxWatchKeep caps what's kept per battle.
const MaxWatchKeep = 96 * 1024

// WatchJoin (C→S): battler's player id u16. The server answers with the
// frames it kept for that player's current battle (as WATCH_FRAMEs).
const MsgWatchJoin MsgType = 0x44

type WatchFrame struct {
	PlayerID uint16
	Data     []byte
}

func (m *WatchFrame) Marshal() []byte {
	w := &writer{}
	w.u16(m.PlayerID)
	w.b = append(w.b, m.Data...)
	return w.b
}

func (m *WatchFrame) Unmarshal(b []byte) error {
	if len(b) < 2 {
		return errors.New("watch frame too short")
	}
	m.PlayerID = uint16(b[0]) | uint16(b[1])<<8
	m.Data = append([]byte(nil), b[2:]...)
	return nil
}
